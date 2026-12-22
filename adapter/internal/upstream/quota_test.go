package upstream

import (
	"encoding/json"
	"fmt"
	"strings"
	"testing"
)

func parseQuotaFixture(t *testing.T, body string) QuotaResponse {
	t.Helper()
	var resp QuotaResponse
	if err := json.Unmarshal([]byte(body), &resp); err != nil {
		t.Fatalf("unmarshal quota fixture: %v", err)
	}
	return resp
}

func TestSelectQuota(t *testing.T) {
	t.Parallel()

	cases := []struct {
		name  string
		body  string
		quota string
		scope string
		fails bool
	}{
		{"percent", quotaFixture, "15.0% left", "test/5 hours", false},
		{"empty", `{"data":[]}`, "--", "--", false},
		{"missing", `{}`, "", "", true},
		{"null", `{"data":null}`, "", "", true},
		{"invalid-type", `{"data":[{"windows":[{"remaining":"10"}]}]}`, "", "", true},
		{"usd", `{"data":[{"provider":"money","windows":[{"name":"Dollars","unit":"usd","amount":0.18,"limit":1,"remaining":81.67,"used":18.33}]}]}`, "0.82 USD left", "money/Dollars", false},
		{"credits", `{"data":[{"provider":"credit","windows":[{"name":"Credits","unit":"credits","amount":75,"limit":100,"remaining":25,"used":75}]}]}`, "25.00 CREDITS left", "credit/Credits", false},
		{"balance", `{"data":[{"provider":"wallet","balance":"$7.99"}]}`, "7.99 USD left", "wallet/balance", false},
		{"credit-balance", `{"data":[{"name":"wallet","balance":"125.5 credits"}]}`, "125.50 CREDITS left", "wallet/balance", false},
		{"no-currency-conversion", `{"data":[{"windows":[{"unit":"usd","remaining":81.67,"used":18.33,"limit":1}]}]}`, "", "", true},
		{"wrong-percent", `{"data":[{"windows":[{"used":3,"remaining":20}]}]}`, "", "", true},
		{"unlimited", `{"data":[{"windows":[{"used":100,"remaining":0,"unlimited":true}]}]}`, "", "", true},
		{"error", `{"data":[{"error":"unavailable","balance":"$9"}]}`, "", "", true},
		{"stale", `{"data":[{"stale":true,"balance":"$9"}]}`, "", "", true},
		{"negative", `{"data":[{"windows":[{"used":120,"remaining":-20}]}]}`, "", "", true},
		{"oversized-balance", `{"data":[{"balance":"1e100 usd"}]}`, "", "", true},
		{"bad-balance", `{"data":[{"balance":"NaN usd"}]}`, "", "", true},
		{"unknown-unit", `{"data":[{"windows":[{"unit":"widgets","amount":1,"limit":2}]}]}`, "", "", true},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			t.Parallel()
			var resp QuotaResponse
			err := json.Unmarshal([]byte(tc.body), &resp)
			var quota, scope string
			if err == nil {
				quota, scope, err = SelectQuota(resp)
			}
			if (err != nil) != tc.fails || quota != tc.quota || scope != tc.scope {
				t.Fatalf("SelectQuota = (%q, %q, %v), want (%q, %q, fails=%v)", quota, scope, err, tc.quota, tc.scope, tc.fails)
			}
		})
	}
}

func TestNextQuotaHoldRefreshAndIdentity(t *testing.T) {
	t.Parallel()

	t.Run("3-acquisition hold active before exhausted", func(t *testing.T) {
		t.Parallel()
		quotas := parseQuotaFixture(t, `{"data":[{"provider":"trial","windows":[{"name":"empty","used":100,"remaining":0}]},{"provider":"active","windows":[{"name":"weekly","used":20,"remaining":80}]}]}`)
		c := &Client{}

		for i := range QuotaHoldAcquisitions {
			q, scope, err := c.NextQuota(quotas)
			if err != nil || q != "80.0% left" || scope != "active/weekly" {
				t.Fatalf("poll %d = (%q, %q, %v)", i+1, q, scope, err)
			}
		}

		q, scope, err := c.NextQuota(quotas)
		if err != nil || q != "0.0% left" || scope != "trial/empty" {
			t.Fatalf("rotated = (%q, %q, %v)", q, scope, err)
		}
	})

	t.Run("refreshes reading and drops vanished window", func(t *testing.T) {
		t.Parallel()
		c := &Client{}

		q, scope, err := c.NextQuota(parseQuotaFixture(t, `{"data":[{"provider":"trial","windows":[{"name":"empty","used":100,"remaining":0}]},{"provider":"active","windows":[{"name":"weekly","used":20,"remaining":80}]}]}`))
		if err != nil || q != "80.0% left" || scope != "active/weekly" {
			t.Fatalf("first = (%q, %q, %v)", q, scope, err)
		}

		q, scope, err = c.NextQuota(parseQuotaFixture(t, `{"data":[{"provider":"trial","windows":[{"name":"empty","used":100,"remaining":0}]},{"provider":"active","windows":[{"name":"weekly","used":30,"remaining":70}]}]}`))
		if err != nil || q != "70.0% left" || scope != "active/weekly" {
			t.Fatalf("refreshed = (%q, %q, %v)", q, scope, err)
		}

		q, scope, err = c.NextQuota(parseQuotaFixture(t, `{"data":[{"provider":"trial","windows":[{"name":"empty","used":100,"remaining":0}]},{"provider":"active","error":"offline","windows":[{"name":"weekly","used":30,"remaining":70}]}]}`))
		if err != nil || q != "0.0% left" || scope != "trial/empty" {
			t.Fatalf("dropped = (%q, %q, %v)", q, scope, err)
		}
	})

	t.Run("tracks raw identity past scope truncation", func(t *testing.T) {
		t.Parallel()
		same := `{"data":[{"provider":"p","windows":[{"name":"wwwwwwwwwwwwwwwwwwwwwwwwA","used":20,"remaining":80},{"name":"wwwwwwwwwwwwwwwwwwwwwwwwB","used":40,"remaining":60}]}]}`
		c := &Client{}
		for i := range QuotaHoldAcquisitions {
			if q, _, err := c.NextQuota(parseQuotaFixture(t, same)); err != nil || q != "80.0% left" {
				t.Fatalf("hold %d = (%q, %v)", i+1, q, err)
			}
		}
		if q, _, err := c.NextQuota(parseQuotaFixture(t, same)); err != nil || q != "60.0% left" {
			t.Fatalf("rotate = (%q, %v)", q, err)
		}
		changed := `{"data":[{"provider":"p","windows":[{"name":"wwwwwwwwwwwwwwwwwwwwwwwwA","used":10,"remaining":90},{"name":"wwwwwwwwwwwwwwwwwwwwwwwwB","used":45,"remaining":55}]}]}`
		if q, _, err := c.NextQuota(parseQuotaFixture(t, changed)); err != nil || q != "55.0% left" {
			t.Fatalf("refresh B = (%q, %v)", q, err)
		}
	})

	t.Run("unlimited window and balance fallback", func(t *testing.T) {
		t.Parallel()
		c := &Client{}
		q, scope, err := c.NextQuota(parseQuotaFixture(t, `{"data":[{"provider":"pro","windows":[{"name":"plan","unlimited":true}]}]}`))
		if err != nil || q != "Unlimited" || scope != "pro/plan" {
			t.Fatalf("unlimited = (%q, %q, %v)", q, scope, err)
		}

		q, scope, err = c.NextQuota(parseQuotaFixture(t, `{"data":[{"provider":"wallet","balance":"$9.50"}]}`))
		if err != nil || q != "9.50 USD left" || scope != "wallet/balance" {
			t.Fatalf("balance fallback = (%q, %q, %v)", q, scope, err)
		}
	})
}

func TestSafeDisplayName(t *testing.T) {
	t.Parallel()

	redacted := []string{
		"person@example.test",
		"https://internal.test",
		"http://internal.test",
		"sk-secret-value",
		"10.0.0.1",
		"account/private",
		`account\private`,
		"api_key_123",
		"bearer-token-value",
		"0123456789abcdef01234567",
	}
	for _, value := range redacted {
		if got := SafeDisplayName(value, "Private"); got != "Private" {
			t.Errorf("SafeDisplayName(%q) = %q, want Private", value, got)
		}
	}

	if got := SafeDisplayName("claude-code", "Agent"); got != "claude-code" {
		t.Errorf("SafeDisplayName(clean) = %q", got)
	}
	if got := SafeDisplayName(strings.Repeat("x", 40), "Agent"); len(got) != 24 {
		t.Errorf("SafeDisplayName truncation len = %d, want 24", len(got))
	}
}

func TestTopAgents(t *testing.T) {
	t.Parallel()

	rows := []UsageRank{
		{ID: "agent-b", Calls: 2},
		{ID: "agent-a", Calls: 8},
		{ID: "agent-c", Calls: 6},
		{ID: "agent-d", Calls: 5},
		{ID: "agent-e", Calls: 4},
		{ID: "person@example.test", Calls: 3},
		{ID: "agent-g", Calls: 1},
		{ID: "idle", Calls: 0},
	}

	got := TopAgents(rows)
	if len(got) != MaxAgentRows {
		t.Fatalf("len(TopAgents) = %d, want %d", len(got), MaxAgentRows)
	}
	wantVals := []string{"8 calls", "6 calls", "5 calls", "4 calls", "3 calls", "2 calls"}
	for i, want := range wantVals {
		if got[i].Value != want {
			t.Fatalf("rank %d = %+v, want %s", i+1, got[i], want)
		}
	}
	if got[4].Name != "Agent" {
		t.Fatalf("expected PII redaction at index 4, got %+v", got[4])
	}
	if rows[0].ID != "agent-b" {
		t.Fatal("TopAgents mutated input slice")
	}

	empty := TopAgents([]UsageRank{{ID: "idle", Calls: 0}})
	if empty == nil || len(empty) != 0 {
		t.Fatalf("expected non-nil empty slice, got %#v", empty)
	}

	named := TopAgents([]UsageRank{{ID: "raw-id", Name: "Display Name", Calls: 10}, {ID: "id-only", Calls: 5}})
	if named[0].Name != "Display Name" || named[1].Name != "id-only" {
		t.Fatalf("label resolution mismatch: %+v", named)
	}
}

func TestProviderQuotas(t *testing.T) {
	t.Parallel()

	t.Run("sorted by model calls and skips unrenderable", func(t *testing.T) {
		t.Parallel()
		body := `{"data":[{"provider":"unused","windows":[{"name":"monthly","used":100,"remaining":0}]},{"provider":"active","windows":[{"name":"weekly","used":25,"remaining":75},{"name":"open","unlimited":true}]},{"provider":"wallet","balance":"$7.99"},{"provider":"credits","windows":[{"name":"fund","unit":"credits","amount":2,"limit":10}]},{"provider":"down","error":"offline"}]}`
		quotas := parseQuotaFixture(t, body)
		got := ProviderQuotas(quotas, []UsageRank{{Provider: "active", Calls: 100}})
		if len(got) != 4 {
			t.Fatalf("len(ProviderQuotas) = %d, want 4: %+v", len(got), got)
		}
		if got[0].Name != "active / weekly" || got[0].Value != "Used 25.0% / Left 75.0%" {
			t.Fatalf("first row = %+v", got[0])
		}
		if got[2].Name != "wallet" || got[2].Value != "7.99 USD left" {
			t.Fatalf("wallet row = %+v", got[2])
		}
		if got[3].Name != "credits / fund" || got[3].Value != "8.00 CREDITS left" {
			t.Fatalf("credits row = %+v", got[3])
		}
	})

	t.Run("cap counts renderable rows only", func(t *testing.T) {
		t.Parallel()
		body := `{"data":[{"provider":"broken","error":"offline","windows":[{"name":"w","used":50,"remaining":50}]},{"provider":"allu","windows":[{"name":"u1","unlimited":true},{"name":"u2","unlimited":true},{"name":"p0","used":10,"remaining":90}]}`
		for i := 1; i <= 12; i++ {
			body += fmt.Sprintf(`,{"provider":"p%d","windows":[{"name":"m","used":%d,"remaining":%d}]}`, i, i, 100-i)
		}
		body += `]}`
		got := ProviderQuotas(parseQuotaFixture(t, body), nil)
		if len(got) != MaxProviderRows {
			t.Fatalf("len = %d, want %d", len(got), MaxProviderRows)
		}
	})

	t.Run("caps balance rows at 12 and returns non-nil empty", func(t *testing.T) {
		t.Parallel()
		var parts []string
		for i := range 13 {
			parts = append(parts, fmt.Sprintf(`{"provider":"wallet%d","balance":"$%d.50"}`, i, i))
		}
		got := ProviderQuotas(parseQuotaFixture(t, `{"data":[`+strings.Join(parts, ",")+`]}`), nil)
		if len(got) != MaxProviderRows {
			t.Fatalf("len = %d, want %d", len(got), MaxProviderRows)
		}

		empty := ProviderQuotas(QuotaResponse{}, nil)
		if empty == nil || len(empty) != 0 {
			t.Fatalf("expected non-nil empty slice, got %#v", empty)
		}
	})
}
