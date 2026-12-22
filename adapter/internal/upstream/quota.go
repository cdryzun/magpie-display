package upstream

import (
	"errors"
	"fmt"
	"math"
	"regexp"
	"sort"
	"strconv"
	"strings"

	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
)

const (
	// QuotaHoldAcquisitions is the number of consecutive polls each quota window
	// stays selected in display mode before advancing to the next window.
	QuotaHoldAcquisitions = 3

	// MaxAgentRows is the maximum number of agent rows returned for /details.
	MaxAgentRows = 6

	// MaxProviderRows is the maximum number of provider quota rows returned for /details.
	MaxProviderRows = 12

	maxSafeDisplayNameBytes = 24
	maxProviderLabelBytes   = 40
)

// QuotaResponse models the /v1/magpie/quotas JSON response.
type QuotaResponse struct {
	Data []QuotaProvider `json:"data"`
}

// QuotaProvider models one provider entry in QuotaResponse.
type QuotaProvider struct {
	Provider string        `json:"provider"`
	Name     string        `json:"name"`
	Balance  string        `json:"balance"`
	Error    string        `json:"error"`
	Stale    bool          `json:"stale"`
	Windows  []QuotaWindow `json:"windows"`
}

// QuotaWindow models one quota window within a provider.
type QuotaWindow struct {
	Name      string   `json:"name"`
	Unit      string   `json:"unit"`
	Remaining *float64 `json:"remaining"`
	Used      *float64 `json:"used"`
	Amount    *float64 `json:"amount"`
	Limit     *float64 `json:"limit"`
	Unlimited bool     `json:"unlimited"`
}

var privateLabelPattern = regexp.MustCompile(`(?i)(@|https?://|sk-|api[_-]?key|token|[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}|[a-f0-9]{24,})`)

// SafeDisplayName redacts strings that resemble emails, URLs, credentials, IPv4 addresses,
// long hex identifiers, or filesystem paths, returning fallback instead. Otherwise it
// sanitizes value to printable ASCII capped at 24 bytes.
func SafeDisplayName(value, fallback string) string {
	if privateLabelPattern.MatchString(value) || strings.ContainsAny(value, `/\`) {
		return fallback
	}
	return protocol.ASCIILabel(value, maxSafeDisplayNameBytes)
}

func finiteNonnegative(n *float64) bool {
	return n != nil && !math.IsNaN(*n) && !math.IsInf(*n, 0) && *n >= 0
}

func isValidPercentWindow(w QuotaWindow) bool {
	return finiteNonnegative(w.Remaining) && *w.Remaining <= 100 &&
		finiteNonnegative(w.Used) && *w.Used <= 100 &&
		math.Abs(*w.Remaining+*w.Used-100) <= 0.1
}

func isValidCurrencyWindow(w QuotaWindow) bool {
	unit := strings.ToLower(strings.TrimSpace(w.Unit))
	return (unit == "usd" || unit == "credits") &&
		finiteNonnegative(w.Amount) && finiteNonnegative(w.Limit) &&
		*w.Amount <= *w.Limit
}

func providerDisplayName(provider QuotaProvider) string {
	name := provider.Provider
	if name == "" {
		name = provider.Name
	}
	return SafeDisplayName(name, "Provider")
}

func scopeName(provider QuotaProvider, window string) string {
	name := providerDisplayName(provider)
	if window != "" {
		name += "/" + SafeDisplayName(window, "Quota")
	}
	return protocol.ASCIILabel(name, protocol.MaxScopeLabelBytes)
}

func validatedBalance(value string) (string, bool) {
	fields := strings.Fields(value)
	var number, unit string
	switch {
	case len(fields) == 1 && strings.HasPrefix(fields[0], "$"):
		number = strings.TrimPrefix(fields[0], "$")
		unit = "USD"
	case len(fields) == 2 && (strings.EqualFold(fields[1], "credits") || strings.EqualFold(fields[1], "usd")):
		number = fields[0]
		unit = strings.ToUpper(fields[1])
	default:
		return "", false
	}

	n, err := strconv.ParseFloat(number, 64)
	if err != nil || !finiteNonnegative(&n) {
		return "", false
	}
	result := strconv.FormatFloat(n, 'f', 2, 64) + " " + unit + " left"
	return result, len(result) <= protocol.MaxQuotaLabelBytes
}

// SelectQuota selects the lowest verified percentage remaining window across active
// providers, falling back to the first valid USD/credits balance when no percentage
// window is present.
func SelectQuota(response QuotaResponse) (string, string, error) {
	if response.Data == nil {
		return "", "", errors.New("quotas response is missing data")
	}
	if len(response.Data) == 0 {
		return "--", "--", nil
	}

	var lowestPercent *float64
	var quota, scope string
	var balance, balanceScope string

	for _, provider := range response.Data {
		if provider.Error != "" || provider.Stale {
			continue
		}
		for _, window := range provider.Windows {
			if window.Unlimited {
				continue
			}
			unit := strings.ToLower(strings.TrimSpace(window.Unit))
			if unit == "" || unit == "%" || unit == "percent" {
				if isValidPercentWindow(window) {
					if lowestPercent == nil || *window.Remaining < *lowestPercent {
						val := *window.Remaining
						lowestPercent = &val
						quota = strconv.FormatFloat(val, 'f', 1, 64) + "% left"
						scope = scopeName(provider, window.Name)
					}
				}
				continue
			}
			if balance == "" && isValidCurrencyWindow(window) {
				candidate := strconv.FormatFloat(*window.Limit-*window.Amount, 'f', 2, 64) + " " + strings.ToUpper(unit) + " left"
				if len(candidate) <= protocol.MaxQuotaLabelBytes {
					balance = candidate
					balanceScope = scopeName(provider, window.Name)
				}
			}
		}
		if balance == "" {
			if val, ok := validatedBalance(provider.Balance); ok {
				balance = val
				balanceScope = scopeName(provider, "balance")
			}
		}
	}

	if lowestPercent != nil {
		return quota, scope, nil
	}
	if balance != "" {
		return balance, balanceScope, nil
	}
	return "", "", errors.New("quotas contain no usable percentage window or balance")
}

// NextQuota cycles through usable quota windows (active windows first, exhausted windows
// second), holding each window for QuotaHoldAcquisitions polls while refreshing its live
// reading on every poll. If the held window disappears, errors, or becomes stale, selection
// advances immediately. Windows are tracked by raw provider/window identity so redaction
// or truncation collisions never mix readings.
func (c *Client) NextQuota(response QuotaResponse) (string, string, error) {
	type choice struct {
		quota    string
		scope    string
		identity string
	}

	var active, exhausted []choice
	for _, provider := range response.Data {
		if provider.Stale || provider.Error != "" {
			continue
		}
		for _, window := range provider.Windows {
			single := provider
			single.Windows = []QuotaWindow{window}
			identity := provider.Provider + "\x00" + window.Name

			if window.Unlimited {
				active = append(active, choice{
					quota:    "Unlimited",
					scope:    scopeName(provider, window.Name),
					identity: identity,
				})
				continue
			}

			q, s, err := SelectQuota(QuotaResponse{Data: []QuotaProvider{single}})
			if err != nil {
				continue
			}
			if strings.HasPrefix(q, "0.0%") || strings.HasPrefix(q, "0.00 ") {
				exhausted = append(exhausted, choice{quota: q, scope: s, identity: identity})
			} else {
				active = append(active, choice{quota: q, scope: s, identity: identity})
			}
		}
	}

	choices := append(active, exhausted...)
	if len(choices) == 0 {
		return SelectQuota(response)
	}

	c.mu.Lock()
	defer c.mu.Unlock()

	c.quotaAge++
	if c.quotaIdentity != "" && c.quotaAge < QuotaHoldAcquisitions {
		for _, item := range choices {
			if item.identity == c.quotaIdentity {
				return item.quota, item.scope, nil
			}
		}
	}

	selected := choices[c.quotaCursor%uint64(len(choices))]
	c.quotaCursor++
	c.quotaAge = 0
	c.quotaIdentity = selected.identity
	return selected.quota, selected.scope, nil
}

// TopAgents returns up to MaxAgentRows non-idle agent usage rows sorted descending by
// call count without mutating the input slice. The returned slice is always non-nil.
func TopAgents(rows []UsageRank) []protocol.DisplayRow {
	sorted := append([]UsageRank(nil), rows...)
	sort.SliceStable(sorted, func(i, j int) bool {
		return sorted[i].Calls > sorted[j].Calls
	})

	result := make([]protocol.DisplayRow, 0, min(len(sorted), MaxAgentRows))
	for _, row := range sorted {
		if row.Calls == 0 {
			continue
		}
		result = append(result, protocol.DisplayRow{
			Name:  SafeDisplayName(row.label(), "Agent"),
			Value: strconv.FormatUint(row.Calls, 10) + " calls",
		})
		if len(result) == MaxAgentRows {
			break
		}
	}
	return result
}

// ProviderQuotas returns up to MaxProviderRows renderable provider quota rows sorted
// descending by model call count without mutating inputs. Stale/errored providers and
// unlimited windows are excluded before applying the cap. The returned slice is always non-nil.
func ProviderQuotas(response QuotaResponse, models []UsageRank) []protocol.DisplayRow {
	callsByProvider := make(map[string]uint64, len(models))
	for _, model := range models {
		callsByProvider[model.Provider] += model.Calls
	}

	providers := append([]QuotaProvider(nil), response.Data...)
	sort.SliceStable(providers, func(i, j int) bool {
		return callsByProvider[providers[i].Provider] > callsByProvider[providers[j].Provider]
	})

	result := make([]protocol.DisplayRow, 0, min(len(providers), MaxProviderRows))
	for _, provider := range providers {
		if provider.Stale || provider.Error != "" {
			continue
		}
		name := providerDisplayName(provider)
		for _, window := range provider.Windows {
			if len(result) >= MaxProviderRows {
				return result
			}
			if window.Unlimited {
				continue
			}
			label := protocol.ASCIILabel(name+" / "+SafeDisplayName(window.Name, "quota"), maxProviderLabelBytes)
			switch {
			case isValidPercentWindow(window):
				result = append(result, protocol.DisplayRow{
					Name:  label,
					Value: fmt.Sprintf("Used %.1f%% / Left %.1f%%", *window.Used, *window.Remaining),
				})
			case isValidCurrencyWindow(window):
				// Preserve the "<amount> <UNIT> left" tail expected by the firmware parser.
				result = append(result, protocol.DisplayRow{
					Name:  label,
					Value: fmt.Sprintf("%.2f %s left", *window.Limit-*window.Amount, strings.ToUpper(strings.TrimSpace(window.Unit))),
				})
			}
		}
		if len(provider.Windows) == 0 && len(result) < MaxProviderRows {
			if balance, ok := validatedBalance(provider.Balance); ok {
				result = append(result, protocol.DisplayRow{
					Name:  name,
					Value: balance,
				})
			}
		}
	}
	return result
}
