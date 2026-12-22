package pipeline

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"log"
	"net"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"

	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
)

type fetchFunc func(context.Context) (protocol.Snapshot, error)

func (f fetchFunc) Fetch(ctx context.Context) (protocol.Snapshot, error) { return f(ctx) }

type shortWriter struct{}

func (shortWriter) Write([]byte) (int, error) { return 1, nil }

type failingWriter struct{}

func (failingWriter) Write([]byte) (int, error) { return 0, io.ErrClosedPipe }

type cancelWriter struct{ cancel context.CancelFunc }

func (w cancelWriter) Write(data []byte) (int, error) {
	w.cancel()
	return len(data), nil
}

func TestStreamOnceAndErrors(t *testing.T) {
	t.Parallel()

	failure := errors.New("fixture acquisition failure")
	for _, fetchErr := range []error{nil, failure} {
		var out, logs bytes.Buffer
		var seen []protocol.Frame
		src := fetchFunc(func(context.Context) (protocol.Snapshot, error) {
			return protocol.Snapshot{Calls: 5}, fetchErr
		})
		got := Stream(context.Background(), src, time.Second, true, &out, log.New(&logs, "", 0), func(f protocol.Frame) {
			seen = append(seen, f)
		})
		if !errors.Is(got, fetchErr) {
			t.Fatalf("Stream error = %v, want %v", got, fetchErr)
		}
		if len(seen) != 1 || seen[0].Version != protocol.VersionV1 {
			t.Fatalf("hook frames = %+v", seen)
		}
		var frame protocol.Frame
		if err := json.Unmarshal(out.Bytes(), &frame); err != nil {
			t.Fatal(err)
		}
		if frame.OK != (fetchErr == nil) || (!frame.OK && frame.Age < 60) {
			t.Fatalf("frame = %+v", frame)
		}
		if fetchErr != nil && logs.Len() == 0 {
			t.Error("expected diagnostic log on fetch error")
		}
	}

	okSrc := fetchFunc(func(context.Context) (protocol.Snapshot, error) { return protocol.Snapshot{}, nil })
	discard := log.New(io.Discard, "", 0)
	for _, w := range []io.Writer{shortWriter{}, failingWriter{}} {
		if err := Stream(context.Background(), okSrc, time.Second, true, w, discard); err == nil {
			t.Error("write failure ignored")
		}
	}
	if err := Stream(context.Background(), okSrc, 0, true, io.Discard, discard); err == nil {
		t.Error("invalid interval accepted")
	}
}

func TestStreamPollingAndCancellation(t *testing.T) {
	t.Parallel()

	ctx, cancel := context.WithCancel(context.Background())
	calls := 0
	src := fetchFunc(func(context.Context) (protocol.Snapshot, error) {
		calls++
		if calls == 2 {
			cancel()
		}
		return protocol.Snapshot{}, nil
	})
	if err := Stream(ctx, src, time.Millisecond, false, io.Discard, log.New(io.Discard, "", 0)); !errors.Is(err, context.Canceled) || calls != 2 {
		t.Fatalf("calls=%d err=%v", calls, err)
	}
	if err := Stream(ctx, src, time.Second, false, io.Discard, log.New(io.Discard, "", 0)); !errors.Is(err, context.Canceled) {
		t.Fatalf("pre-cancelled err = %v", err)
	}

	ctx, cancel = context.WithCancel(context.Background())
	okSrc := fetchFunc(func(context.Context) (protocol.Snapshot, error) { return protocol.Snapshot{}, nil })
	if err := Stream(ctx, okSrc, time.Hour, false, cancelWriter{cancel: cancel}, log.New(io.Discard, "", 0)); !errors.Is(err, context.Canceled) {
		t.Fatalf("post-write cancel err = %v", err)
	}
}

func fakeMagpieServer(t *testing.T) *httptest.Server {
	t.Helper()
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Authorization") != "Bearer fixture-key" {
			http.Error(w, "unauthorized", http.StatusUnauthorized)
			return
		}
		switch r.URL.Path {
		case "/v1/magpie/usage":
			_, _ = io.WriteString(w, `{"period":"today","calls":12,"errors":0,"input":1000,"output":500,"cache_read":200,"reasoning":0,"ttft_ms":3000,"timed":3,"agents":[{"id":"claude","calls":12}]}`)
		case "/v1/magpie/quotas":
			_, _ = io.WriteString(w, `{"data":[{"provider":"alpha","windows":[{"name":"weekly","used":20,"remaining":80}]}]}`)
		default:
			http.NotFound(w, r)
		}
	}))
	t.Cleanup(srv.Close)
	return srv
}

func TestRunOnceAndValidation(t *testing.T) {
	t.Parallel()

	api := fakeMagpieServer(t)
	env := Env{APIKey: "fixture-key"}

	var stdout, stderr bytes.Buffer
	err := Run(context.Background(), []string{"--url", api.URL, "--once", "--port", "/definitely/not/a/device"}, env, &stdout, &stderr)
	if err != nil {
		t.Fatalf("Run(--once) error = %v", err)
	}
	var frame protocol.Frame
	if err := json.Unmarshal(stdout.Bytes(), &frame); err != nil || !frame.OK || frame.Calls != 12 {
		t.Fatalf("frame = %+v err = %v", frame, err)
	}

	for _, args := range [][]string{
		{"--bad"},
		{"--url", "http://example.com"},
		{"--url", api.URL, "--port", "/invalid"},
		{"--url", api.URL, "--listen", "127.0.0.1:0"},
	} {
		if err := Run(context.Background(), args, env, io.Discard, io.Discard); err == nil {
			t.Errorf("Run(%v) succeeded, want error", args)
		}
	}

	if err := Run(context.Background(), []string{"--url", api.URL}, Env{}, io.Discard, io.Discard); err == nil {
		t.Error("Run with missing key succeeded")
	}

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if err := Run(ctx, []string{"--url", api.URL}, env, io.Discard, io.Discard); !errors.Is(err, context.Canceled) {
		t.Fatalf("cancelled Run err = %v", err)
	}

	if err := Run(context.Background(), []string{"--url", api.URL, "--duration=40ms"}, env, io.Discard, io.Discard); !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("duration Run err = %v", err)
	}
}

func TestRunWithSnapshotListener(t *testing.T) {
	t.Parallel()

	api := fakeMagpieServer(t)
	env := Env{
		APIKey:       "fixture-key",
		DisplayToken: "lan-secret",
	}

	// Invalid listen address must fail immediately.
	if err := Run(
		context.Background(),
		[]string{"--url", api.URL, "--listen", "127.0.0.1:-1"},
		env,
		io.Discard,
		io.Discard,
	); err == nil {
		t.Fatal("invalid listen address accepted")
	}

	// Reserve a free loopback port, then hand it to Run and poll /snapshot and /details.
	probe, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	addr := probe.Addr().String()
	_ = probe.Close()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	var stdout bytes.Buffer
	done := make(chan error, 1)
	go func() {
		done <- Run(
			ctx,
			[]string{"--url", api.URL, "--listen", addr, "--allow-insecure-http"},
			env,
			&stdout,
			io.Discard,
		)
	}()

	client := &http.Client{Timeout: time.Second}
	deadline := time.Now().Add(2 * time.Second)
	var snapResp *http.Response
	for time.Now().Before(deadline) {
		req, _ := http.NewRequest(http.MethodGet, "http://"+addr+"/snapshot", nil)
		req.Header.Set("Authorization", "Bearer lan-secret")
		resp, err := client.Do(req)
		if err == nil && resp.StatusCode == http.StatusOK {
			snapResp = resp
			break
		}
		if resp != nil {
			_ = resp.Body.Close()
		}
		time.Sleep(15 * time.Millisecond)
	}
	if snapResp == nil {
		cancel()
		<-done
		t.Fatal("timed out waiting for /snapshot 200 OK")
	}
	body, err := io.ReadAll(snapResp.Body)
	_ = snapResp.Body.Close()
	if err != nil {
		t.Fatal(err)
	}
	var frame protocol.Frame
	if err := json.Unmarshal(body, &frame); err != nil || frame.Version != protocol.VersionV3 || frame.Calls != 12 {
		t.Fatalf("snapshot response = %q err = %v", body, err)
	}

	req, _ := http.NewRequest(http.MethodGet, "http://"+addr+"/details", nil)
	req.Header.Set("Authorization", "Bearer lan-secret")
	detResp, err := client.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	detBody, err := io.ReadAll(detResp.Body)
	_ = detResp.Body.Close()
	if err != nil || detResp.StatusCode != http.StatusOK {
		t.Fatalf("details status=%d err=%v", detResp.StatusCode, err)
	}
	var details struct {
		Agents    []protocol.DisplayRow `json:"agents"`
		Providers []protocol.DisplayRow `json:"providers"`
	}
	if err := json.Unmarshal(detBody, &details); err != nil || len(details.Agents) != 1 || len(details.Providers) != 1 {
		t.Fatalf("details body = %q err = %v", detBody, err)
	}

	cancel()
	if err := <-done; !errors.Is(err, context.Canceled) {
		t.Fatalf("Run(--listen) err = %v, want Canceled", err)
	}
}
