package upstream

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"math"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

const (
	usageFixture = `{"period":"today","calls":100,"errors":2,"input":9007199254740993,"output":200,"cache_read":18446744073709551615,"reasoning":30,"ttft_ms":15000,"timed":3,"series":[{"calls":1,"input":1}]}`
	quotaFixture = `{"data":[{"provider":"balance","windows":[{"name":"Dollars","unit":"usd","amount":0.18,"limit":1,"used":18.33,"remaining":81.67}]},{"provider":"test","windows":[{"name":"Weekly","used":25,"remaining":75},{"name":"5 hours","used":85,"remaining":15}]}]}`
)

func newTestAPI(t *testing.T, handler http.HandlerFunc, opts ...Option) (*Client, *httptest.Server) {
	t.Helper()
	srv := httptest.NewServer(handler)
	t.Cleanup(srv.Close)
	c, err := NewClient(srv.URL, "fixture-key", opts...)
	if err != nil {
		t.Fatalf("NewClient(%q) error = %v", srv.URL, err)
	}
	return c, srv
}

func fixtureHandler(t *testing.T) http.HandlerFunc {
	t.Helper()
	return func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Authorization") != "Bearer fixture-key" || r.Header.Get("Accept") != "application/json" {
			t.Error("missing authentication or accept header")
		}
		switch r.URL.Path {
		case "/v1/magpie/usage":
			if r.URL.RawQuery != "period=today" {
				t.Errorf("usage query = %q, want period=today", r.URL.RawQuery)
			}
			_, _ = io.WriteString(w, usageFixture)
		case "/v1/magpie/quotas":
			if r.URL.RawQuery != "" {
				t.Errorf("unexpected quota query = %q", r.URL.RawQuery)
			}
			_, _ = io.WriteString(w, quotaFixture)
		default:
			t.Errorf("unexpected path %s", r.URL.Path)
			http.Error(w, "unauthorized", http.StatusUnauthorized)
		}
	}
}

func TestURLAndKeyValidation(t *testing.T) {
	t.Parallel()

	validDefault := []string{
		"https://api.example.test",
		"https://api.example.test/",
		"http://127.0.0.1:3425",
		"http://localhost:3425",
		"http://[::1]:3425",
	}
	for _, raw := range validDefault {
		if _, err := NewClient(raw, "fixture"); err != nil {
			t.Errorf("NewClient(%q) unexpected error: %v", raw, err)
		}
	}

	rejectedDefault := []string{
		"%",
		"https://",
		"http://example.com",
		"http://192.0.2.10:3425",
		"ftp://127.0.0.1:3425",
		"https://key@example.com",
		"https://example.com/path",
		"https://example.com?x=y",
		"https://example.com/#x",
	}
	for _, raw := range rejectedDefault {
		if _, err := NewClient(raw, "fixture"); err == nil {
			t.Errorf("NewClient(%q) succeeded, want error", raw)
		}
	}

	if _, err := NewClient("http://192.0.2.10:3425", "fixture", WithAllowInsecureHTTP(true)); err != nil {
		t.Fatalf("AllowInsecureHTTP rejected LAN HTTP: %v", err)
	}
	if _, err := NewClient("ftp://192.0.2.10:3425", "fixture", WithAllowInsecureHTTP(true)); err == nil {
		t.Error("AllowInsecureHTTP accepted non-HTTP scheme")
	}

	for _, badKey := range []string{"", "a\nb", "a\x00b", strings.Repeat("k", 8193)} {
		if _, err := NewClient("https://example.com", badKey); err == nil {
			t.Error("accepted invalid API key")
		}
	}
}

func TestFetchTodayAggregate(t *testing.T) {
	t.Parallel()

	c, _ := newTestAPI(t, fixtureHandler(t))
	snap, err := c.Fetch(context.Background())
	if err != nil {
		t.Fatalf("Fetch() error = %v", err)
	}
	if snap.Calls != 100 || snap.Errors != 2 || snap.Input != 9007199254740993 ||
		snap.Cache != math.MaxUint64 || snap.TTFT != 5000 ||
		snap.Quota != "15.0% left" || snap.Scope != "test/5 hours" {
		t.Fatalf("unexpected snapshot: %+v", snap)
	}
}

func TestUsageExtendedFieldsAndValidation(t *testing.T) {
	t.Parallel()

	body := strings.TrimSuffix(usageFixture, "}") + `,"cost":1.234567,"retried":4,"sessionCount":8,"unpriced":2,"decode_ms":2000,"decode_out":100}`
	var usage UsageResponse
	if err := json.Unmarshal([]byte(body), &usage); err != nil {
		t.Fatal(err)
	}
	snap, err := usage.ToSnapshot()
	if err != nil {
		t.Fatalf("ToSnapshot() error = %v", err)
	}
	if snap.CostMicros != 1234567 || snap.SpeedTenths != 500 || snap.Retries != 4 || snap.Sessions != 8 || snap.Unpriced != 2 || snap.Timed != 3 {
		t.Fatalf("unexpected extended fields: %+v", snap)
	}

	malformed := map[string]string{
		"empty":         `{}`,
		"null":          `null`,
		"wrong-period":  strings.Replace(usageFixture, `"today"`, `"30d"`, 1),
		"missing":       strings.Replace(usageFixture, `"input":9007199254740993,`, "", 1),
		"null-counter":  strings.Replace(usageFixture, `"input":9007199254740993`, `"input":null`, 1),
		"string":        strings.Replace(usageFixture, `"calls":100`, `"calls":"100"`, 1),
		"fraction":      strings.Replace(usageFixture, `"calls":100`, `"calls":1.5`, 1),
		"negative":      strings.Replace(usageFixture, `"calls":100`, `"calls":-1`, 1),
		"overflow":      strings.Replace(usageFixture, `"calls":100`, `"calls":18446744073709551616`, 1),
		"errors":        strings.Replace(usageFixture, `"errors":2`, `"errors":101`, 1),
		"timed":         strings.Replace(usageFixture, `"timed":3`, `"timed":101`, 1),
		"zero-timed":    strings.Replace(usageFixture, `"timed":3`, `"timed":0`, 1),
		"ttft-overflow": strings.Replace(usageFixture, `"ttft_ms":15000`, `"ttft_ms":18446744073709551615`, 1),
		"neg-cost":      strings.TrimSuffix(usageFixture, "}") + `,"cost":-1}`,
		"huge-speed":    strings.TrimSuffix(usageFixture, "}") + `,"decode_ms":1,"decode_out":18446744073709551615}`,
	}
	for name, payload := range malformed {
		t.Run(name, func(t *testing.T) {
			t.Parallel()
			c, _ := newTestAPI(t, func(w http.ResponseWriter, r *http.Request) {
				_, _ = io.WriteString(w, payload)
			})
			if _, err := c.Fetch(context.Background()); err == nil {
				t.Fatal("accepted invalid usage payload")
			}
		})
	}

	zero := strings.NewReplacer(
		`"calls":100`, `"calls":0`,
		`"errors":2`, `"errors":0`,
		`"timed":3`, `"timed":0`,
		`"ttft_ms":15000`, `"ttft_ms":0`,
	).Replace(usageFixture)
	var zeroResp UsageResponse
	if err := json.Unmarshal([]byte(zero), &zeroResp); err != nil {
		t.Fatal(err)
	}
	if s, err := zeroResp.ToSnapshot(); err != nil || s.TTFT != 0 {
		t.Fatalf("valid zero usage rejected: %+v %v", s, err)
	}
}

func TestHTTPFailuresAndDisplayDegradation(t *testing.T) {
	t.Parallel()

	cases := []struct {
		name   string
		status int
		body   string
	}{
		{"unauthorized", http.StatusUnauthorized, "secret-must-not-appear"},
		{"redirect", http.StatusFound, ""},
		{"empty", http.StatusOK, ""},
		{"array", http.StatusOK, `[]`},
		{"trailing", http.StatusOK, usageFixture + `{}`},
		{"malformed", http.StatusOK, `{`},
		{"oversize", http.StatusOK, strings.Repeat(" ", MaxResponseBytes+1)},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			t.Parallel()
			c, _ := newTestAPI(t, func(w http.ResponseWriter, r *http.Request) {
				if tc.status == http.StatusFound {
					w.Header().Set("Location", "https://other.example.test/login")
				}
				w.WriteHeader(tc.status)
				_, _ = io.WriteString(w, tc.body)
			})
			_, err := c.Fetch(context.Background())
			if err == nil || strings.Contains(err.Error(), "secret-must-not-appear") {
				t.Fatalf("unexpected error: %v", err)
			}
		})
	}

	t.Run("quota error fails non-display mode", func(t *testing.T) {
		t.Parallel()
		c, _ := newTestAPI(t, func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path == "/v1/magpie/usage" {
				_, _ = io.WriteString(w, usageFixture)
				return
			}
			w.WriteHeader(http.StatusUnauthorized)
		})
		if _, err := c.Fetch(context.Background()); err == nil {
			t.Fatal("quota error ignored in non-display mode")
		}
	})

	t.Run("quota failure degrades gracefully in display mode", func(t *testing.T) {
		t.Parallel()
		c, _ := newTestAPI(t, func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path == "/v1/magpie/usage" {
				_, _ = io.WriteString(w, usageFixture)
				return
			}
			w.WriteHeader(http.StatusServiceUnavailable)
		}, WithDisplayMode(true))
		snap, err := c.Fetch(context.Background())
		if err != nil || snap.Calls != 100 || snap.Quota != "Unavailable" || snap.Scope != "Quota API unavailable" || snap.Providers == nil {
			t.Fatalf("partial = %+v err = %v", snap, err)
		}
	})

	t.Run("unusable quota degrades gracefully in display mode", func(t *testing.T) {
		t.Parallel()
		c, _ := newTestAPI(t, func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path == "/v1/magpie/usage" {
				_, _ = io.WriteString(w, usageFixture)
				return
			}
			_, _ = io.WriteString(w, `{"data":[{"provider":"down","error":"offline"}]}`)
		}, WithDisplayMode(true))
		snap, err := c.Fetch(context.Background())
		if err != nil || snap.Quota != "Unavailable" || snap.Scope != "No usable quota" {
			t.Fatalf("unusable quota = %+v err = %v", snap, err)
		}
	})
}

type roundTripFunc func(*http.Request) (*http.Response, error)

func (f roundTripFunc) RoundTrip(r *http.Request) (*http.Response, error) { return f(r) }

type brokenBody struct{}

func (brokenBody) Read([]byte) (int, error) { return 0, errors.New("fixture read failure") }
func (brokenBody) Close() error             { return nil }

func TestNetworkErrorsAndCancellation(t *testing.T) {
	t.Parallel()

	c, err := NewClient("https://example.com", "fixture", WithTransport(roundTripFunc(func(*http.Request) (*http.Response, error) {
		return nil, errors.New("secret-proxy-password")
	})))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := c.Fetch(context.Background()); err == nil || strings.Contains(err.Error(), "secret-proxy-password") {
		t.Fatalf("unsafe transport error: %v", err)
	}

	c2, err := NewClient("https://example.com", "fixture", WithTransport(roundTripFunc(func(*http.Request) (*http.Response, error) {
		return &http.Response{StatusCode: http.StatusOK, Body: brokenBody{}, Header: make(http.Header)}, nil
	})))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := c2.Fetch(context.Background()); err == nil {
		t.Fatal("broken response body ignored")
	}

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	c3, err := NewClient("https://example.com", "fixture", WithTransport(roundTripFunc(func(r *http.Request) (*http.Response, error) {
		return nil, r.Context().Err()
	})))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := c3.Fetch(ctx); !errors.Is(err, context.Canceled) {
		t.Fatalf("cancel err = %v", err)
	}

	c4, _ := newTestAPI(t, func(w http.ResponseWriter, r *http.Request) {
		<-r.Context().Done()
	}, WithTimeout(time.Second))
	ctx, cancel = context.WithTimeout(context.Background(), 30*time.Millisecond)
	defer cancel()
	started := time.Now()
	if _, err := c4.Fetch(ctx); !errors.Is(err, context.DeadlineExceeded) || time.Since(started) > time.Second {
		t.Fatalf("timeout err = %v elapsed = %v", err, time.Since(started))
	}
}
