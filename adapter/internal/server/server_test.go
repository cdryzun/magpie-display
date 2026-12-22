package server

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strconv"
	"sync"
	"testing"
	"time"

	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
)

func doRequest(t *testing.T, handler http.Handler, method, path, token string) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(method, path, nil)
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	rec := httptest.NewRecorder()
	handler.ServeHTTP(rec, req)
	return rec
}

func TestSnapshotServerAuthAndLifecycle(t *testing.T) {
	t.Parallel()

	srv := New("dev-token")

	if rec := doRequest(t, srv, http.MethodGet, "/snapshot", ""); rec.Code != http.StatusUnauthorized {
		t.Fatalf("missing token status = %d, want 401", rec.Code)
	} else if rec.Header().Get("Cache-Control") != "no-store" {
		t.Fatalf("missing Cache-Control: no-store on 401")
	}

	if rec := doRequest(t, srv, http.MethodGet, "/snapshot", "wrong"); rec.Code != http.StatusUnauthorized {
		t.Fatalf("wrong token status = %d, want 401", rec.Code)
	}

	if rec := doRequest(t, srv, http.MethodPost, "/snapshot", "dev-token"); rec.Code != http.StatusMethodNotAllowed {
		t.Fatalf("POST status = %d, want 405", rec.Code)
	}

	if rec := doRequest(t, srv, http.MethodGet, "/snapshot", "dev-token"); rec.Code != http.StatusServiceUnavailable {
		t.Fatalf("before publish status = %d, want 503", rec.Code)
	}

	now := time.Unix(1_700_000_000, 0)
	srv.now = func() time.Time { return now }
	srv.Publish(protocol.Frame{
		Version:    protocol.VersionV1,
		OK:         true,
		Calls:      10,
		Errors:     1,
		CostMicros: 1234567,
		Scope:      "today",
	}, now.Add(-30*time.Second))

	rec := doRequest(t, srv, http.MethodGet, "/snapshot", "dev-token")
	if rec.Code != http.StatusOK {
		t.Fatalf("snapshot status = %d body = %s", rec.Code, rec.Body)
	}
	if ct := rec.Header().Get("Content-Type"); ct != "application/x-ndjson" {
		t.Fatalf("Content-Type = %q, want application/x-ndjson", ct)
	}
	if cc := rec.Header().Get("Cache-Control"); cc != "no-store" {
		t.Fatalf("Cache-Control = %q, want no-store", cc)
	}

	var fields map[string]json.RawMessage
	if err := json.Unmarshal(rec.Body.Bytes(), &fields); err != nil {
		t.Fatal(err)
	}
	if len(fields) != 19 {
		t.Fatalf("field count = %d, want 19: %s", len(fields), rec.Body)
	}
	if string(fields["v"]) != "3" || string(fields["speed_tenths"]) != "0" || string(fields["cost_usd_micros"]) != "1234567" {
		t.Fatalf("unexpected v3 wire payload: %s", rec.Body)
	}

	var first protocol.Frame
	if err := json.Unmarshal(rec.Body.Bytes(), &first); err != nil {
		t.Fatal(err)
	}
	if first.Version != protocol.VersionV3 || !first.OK || first.Seq != 1 || first.Calls != 10 || first.Age != 30 {
		t.Fatalf("first frame = %+v", first)
	}

	// Second poll advances seq independently.
	rec2 := doRequest(t, srv, http.MethodGet, "/snapshot", "dev-token")
	var second protocol.Frame
	if err := json.Unmarshal(rec2.Body.Bytes(), &second); err != nil {
		t.Fatal(err)
	}
	if second.Seq != 2 {
		t.Fatalf("second seq = %d, want 2", second.Seq)
	}

	// Failed acquisition must not reset freshness timestamp.
	srv.Publish(protocol.Frame{Version: protocol.VersionV1, OK: false, Calls: 10}, now)
	rec3 := doRequest(t, srv, http.MethodGet, "/snapshot", "dev-token")
	var staleFields map[string]json.RawMessage
	if err := json.Unmarshal(rec3.Body.Bytes(), &staleFields); err != nil {
		t.Fatal(err)
	}
	age, err := strconv.ParseUint(string(staleFields["age"]), 10, 32)
	if err != nil || age != 30 {
		t.Fatalf("stale age = %s (%v), want 30", staleFields["age"], err)
	}

	if rec := doRequest(t, srv, http.MethodGet, "/unknown", "dev-token"); rec.Code != http.StatusNotFound {
		t.Fatalf("unknown path status = %d, want 404", rec.Code)
	}
}

func TestDetailsEndpointAndEmptyArrays(t *testing.T) {
	t.Parallel()

	srv := New("tok")
	srv.Publish(protocol.Frame{OK: true}, time.Now())

	rec := doRequest(t, srv, http.MethodGet, "/details", "tok")
	if rec.Code != http.StatusOK {
		t.Fatalf("details status = %d", rec.Code)
	}
	if ct := rec.Header().Get("Content-Type"); ct != "application/json" {
		t.Fatalf("Content-Type = %q", ct)
	}
	if got := rec.Body.String(); got != "{\"agents\":[],\"providers\":[]}\n" {
		t.Fatalf("empty details = %q", got)
	}

	srv.Publish(protocol.Frame{
		OK:        true,
		Agents:    []protocol.DisplayRow{{Name: "agent-a", Value: "12 calls"}},
		Providers: []protocol.DisplayRow{{Name: "p / weekly", Value: "Used 20.0% / Left 80.0%"}},
	}, time.Now())
	rec = doRequest(t, srv, http.MethodGet, "/details", "tok")
	var payload detailsPayload
	if err := json.Unmarshal(rec.Body.Bytes(), &payload); err != nil {
		t.Fatal(err)
	}
	if len(payload.Agents) != 1 || payload.Agents[0].Name != "agent-a" || len(payload.Providers) != 1 {
		t.Fatalf("details payload = %+v", payload)
	}
}

func TestSnapshotServerEncodeErrorAndConcurrency(t *testing.T) {
	t.Parallel()

	srv := New("tok")
	srv.Publish(protocol.Frame{OK: true, Calls: 1, Errors: 5}, time.Now())
	if rec := doRequest(t, srv, http.MethodGet, "/snapshot", "tok"); rec.Code != http.StatusInternalServerError {
		t.Fatalf("invalid frame status = %d, want 500", rec.Code)
	}

	srv.Publish(protocol.Frame{OK: true, Calls: 5, Errors: 1}, time.Now())
	var wg sync.WaitGroup
	for i := range 8 {
		wg.Add(1)
		go func(id int) {
			defer wg.Done()
			for j := range 20 {
				if (id+j)%2 == 0 {
					srv.Publish(protocol.Frame{OK: true, Calls: uint64(j + 1)}, time.Now())
				} else {
					rec := doRequest(t, srv, http.MethodGet, "/snapshot", "tok")
					if rec.Code != http.StatusOK {
						t.Errorf("concurrent poll status = %d", rec.Code)
					}
				}
			}
		}(i)
	}
	wg.Wait()
}
