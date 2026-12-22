package upstream

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"net/http"
	"net/netip"
	"net/url"
	"strings"
	"sync"
	"time"

	"github.com/cdryzun/magpie-display/adapter/internal/config"
	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
)

const (
	// MaxResponseBytes caps any single Magpie API response body at 2 MiB.
	MaxResponseBytes = 2 << 20

	// DefaultTimeout is the per-request and per-fetch HTTP timeout.
	DefaultTimeout = 10 * time.Second

	usagePath  = "/v1/magpie/usage"
	quotasPath = "/v1/magpie/quotas"
)

// Option configures a Client created by NewClient.
type Option func(*clientConfig)

type clientConfig struct {
	allowInsecureHTTP bool
	displayMode       bool
	transport         http.RoundTripper
	timeout           time.Duration
}

// WithAllowInsecureHTTP allows plain HTTP for non-loopback LAN Magpie origins.
func WithAllowInsecureHTTP(allow bool) Option {
	return func(cfg *clientConfig) {
		cfg.allowInsecureHTTP = allow
	}
}

// WithDisplayMode enables LAN display behavior: rotating quotas with a 3-acquisition hold
// and degrading gracefully when the quotas endpoint is unavailable.
func WithDisplayMode(enabled bool) Option {
	return func(cfg *clientConfig) {
		cfg.displayMode = enabled
	}
}

// WithTransport overrides the underlying HTTP RoundTripper (primarily for testing).
func WithTransport(transport http.RoundTripper) Option {
	return func(cfg *clientConfig) {
		cfg.transport = transport
	}
}

// WithTimeout overrides the default HTTP request timeout.
func WithTimeout(timeout time.Duration) Option {
	return func(cfg *clientConfig) {
		if timeout > 0 {
			cfg.timeout = timeout
		}
	}
}

// Client fetches today's usage and quota snapshots from a Magpie HTTP API origin.
type Client struct {
	base        *url.URL
	key         string
	http        *http.Client
	timeout     time.Duration
	displayMode bool

	mu            sync.Mutex
	quotaCursor   uint64
	quotaAge      uint64
	quotaIdentity string
}

// NewClient validates rawURL and apiKey and constructs a Magpie upstream Client.
// By default only HTTPS origins and loopback HTTP origins are accepted; pass
// WithAllowInsecureHTTP(true) to opt in to plain HTTP on non-loopback LAN hosts.
func NewClient(rawURL, apiKey string, opts ...Option) (*Client, error) {
	cfg := clientConfig{timeout: DefaultTimeout}
	for _, opt := range opts {
		if opt != nil {
			opt(&cfg)
		}
	}

	u, err := url.Parse(rawURL)
	if err != nil || u.Host == "" || u.User != nil || u.RawQuery != "" || u.Fragment != "" || (u.Path != "" && u.Path != "/") {
		return nil, errors.New("URL must be an origin without credentials, path, query or fragment")
	}

	switch u.Scheme {
	case "https":
		// Always allowed.
	case "http":
		if !isLoopbackHost(u.Hostname()) && !cfg.allowInsecureHTTP {
			return nil, errors.New("URL must use HTTPS (HTTP is allowed only on loopback unless --allow-insecure-http is enabled)")
		}
	default:
		return nil, errors.New("URL scheme must be https or http")
	}

	if apiKey == "" || len(apiKey) > config.MaxAPIKeyBytes || strings.ContainsAny(apiKey, "\r\n\x00") {
		return nil, errors.New("API key is missing or invalid")
	}

	return &Client{
		base:        u,
		key:         apiKey,
		timeout:     cfg.timeout,
		displayMode: cfg.displayMode,
		http: &http.Client{
			Timeout:   cfg.timeout,
			Transport: cfg.transport,
			// Never follow redirects so credentials cannot leak cross-origin and
			// HTML login pages are rejected instead of parsed as JSON.
			CheckRedirect: func(*http.Request, []*http.Request) error {
				return http.ErrUseLastResponse
			},
		},
	}, nil
}

func isLoopbackHost(host string) bool {
	if strings.EqualFold(host, "localhost") {
		return true
	}
	addr, err := netip.ParseAddr(host)
	return err == nil && addr.IsLoopback()
}

func (c *Client) get(ctx context.Context, path, rawQuery string, target any) error {
	u := *c.base
	u.Path = path
	u.RawQuery = rawQuery

	req, err := http.NewRequestWithContext(ctx, http.MethodGet, u.String(), nil)
	if err != nil {
		return errors.New("cannot create API request")
	}
	req.Header.Set("Authorization", "Bearer "+c.key)
	req.Header.Set("Accept", "application/json")

	resp, err := c.http.Do(req)
	if err != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		// Never surface raw transport errors that may embed upstream proxy/middleware credentials.
		return errors.New("API request failed (network, TLS or timeout)")
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		return fmt.Errorf("%s: HTTP %d", path, resp.StatusCode)
	}

	body, err := io.ReadAll(io.LimitReader(resp.Body, MaxResponseBytes+1))
	if err != nil {
		return errors.New("cannot read API response")
	}
	if len(body) > MaxResponseBytes {
		return errors.New("API response exceeds 2 MiB")
	}

	decoder := json.NewDecoder(bytes.NewReader(body))
	if err := decoder.Decode(target); err != nil {
		return fmt.Errorf("%s: invalid JSON or field type", path)
	}
	if err := decoder.Decode(new(any)); err != io.EOF {
		return errors.New("API response contains trailing data")
	}
	return nil
}

// UsageRank represents a ranked agent or model entry in the Magpie usage payload.
type UsageRank struct {
	ID       string `json:"id"`
	Name     string `json:"name"`
	Provider string `json:"provider"`
	Calls    uint64 `json:"calls"`
}

func (r UsageRank) label() string {
	if r.Name != "" {
		return r.Name
	}
	return r.ID
}

// UsageResponse models the /v1/magpie/usage?period=today JSON response.
type UsageResponse struct {
	Agents    []UsageRank `json:"agents"`
	Models    []UsageRank `json:"models"`
	Cost      float64     `json:"cost"`
	Retries   uint64      `json:"retried"`
	Sessions  uint64      `json:"sessionCount"`
	Unpriced  uint64      `json:"unpriced"`
	DecodeMS  uint64      `json:"decode_ms"`
	DecodeOut uint64      `json:"decode_out"`
	Period    string      `json:"period"`
	Calls     *uint64     `json:"calls"`
	Errors    *uint64     `json:"errors"`
	Input     *uint64     `json:"input"`
	Output    *uint64     `json:"output"`
	Cache     *uint64     `json:"cache_read"`
	Reason    *uint64     `json:"reasoning"`
	TTFT      *uint64     `json:"ttft_ms"`
	Timed     *uint64     `json:"timed"`
}

// ToSnapshot validates all aggregate counters and converts UsageResponse into a Snapshot.
func (u UsageResponse) ToSnapshot() (protocol.Snapshot, error) {
	if u.Period != "today" {
		return protocol.Snapshot{}, errors.New("usage response period is not today")
	}
	for _, field := range []*uint64{u.Calls, u.Errors, u.Input, u.Output, u.Cache, u.Reason, u.TTFT, u.Timed} {
		if field == nil {
			return protocol.Snapshot{}, errors.New("usage response is missing required counters")
		}
	}
	if *u.Errors > *u.Calls || *u.Timed > *u.Calls || (*u.Timed == 0 && *u.TTFT != 0) {
		return protocol.Snapshot{}, errors.New("usage counters are inconsistent")
	}

	avgTTFT := uint64(0)
	if *u.Timed != 0 {
		avgTTFT = *u.TTFT / *u.Timed
	}
	if avgTTFT > math.MaxUint32 {
		return protocol.Snapshot{}, errors.New("average TTFT exceeds uint32 milliseconds")
	}
	if math.IsNaN(u.Cost) || math.IsInf(u.Cost, 0) || u.Cost < 0 || u.Cost >= float64(math.MaxUint64)/1e6 {
		return protocol.Snapshot{}, errors.New("invalid reported cost")
	}

	speed := 0.0
	if u.DecodeMS > 0 {
		speed = float64(u.DecodeOut) * 10000 / float64(u.DecodeMS)
	}
	if math.IsNaN(speed) || math.IsInf(speed, 0) || speed > math.MaxUint32 {
		return protocol.Snapshot{}, errors.New("invalid decoding rate")
	}

	return protocol.Snapshot{
		Calls:       *u.Calls,
		Errors:      *u.Errors,
		Input:       *u.Input,
		Output:      *u.Output,
		Cache:       *u.Cache,
		Reason:      *u.Reason,
		TTFT:        uint32(avgTTFT),
		CostMicros:  uint64(u.Cost * 1e6),
		Retries:     u.Retries,
		Sessions:    u.Sessions,
		Unpriced:    u.Unpriced,
		Timed:       *u.Timed,
		SpeedTenths: uint32(speed),
	}, nil
}

// Fetch acquires today's usage and quota readings from Magpie and returns a validated Snapshot.
func (c *Client) Fetch(ctx context.Context) (protocol.Snapshot, error) {
	ctx, cancel := context.WithTimeout(ctx, c.timeout)
	defer cancel()

	var usage UsageResponse
	if err := c.get(ctx, usagePath, "period=today", &usage); err != nil {
		return protocol.Snapshot{}, err
	}

	snapshot, err := usage.ToSnapshot()
	if err != nil {
		return protocol.Snapshot{}, err
	}
	snapshot.Agents = TopAgents(usage.Agents)
	snapshot.Providers = []protocol.DisplayRow{}

	var quotas QuotaResponse
	if err := c.get(ctx, quotasPath, "", &quotas); err != nil {
		if !c.displayMode {
			return protocol.Snapshot{}, err
		}
		snapshot.Quota = "Unavailable"
		snapshot.Scope = "Quota API unavailable"
		return snapshot, nil
	}

	snapshot.Providers = ProviderQuotas(quotas, usage.Models)
	if c.displayMode {
		snapshot.Quota, snapshot.Scope, err = c.NextQuota(quotas)
	} else {
		snapshot.Quota, snapshot.Scope, err = SelectQuota(quotas)
	}
	if err != nil {
		if !c.displayMode {
			return protocol.Snapshot{}, err
		}
		snapshot.Quota = "Unavailable"
		snapshot.Scope = "No usable quota"
	}
	return snapshot, nil
}
