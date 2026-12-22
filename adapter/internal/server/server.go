package server

import (
	"crypto/subtle"
	"encoding/json"
	"math"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/cdryzun/magpie-display/adapter/internal/protocol"
)

// SnapshotServer serves the latest acquired usage frame and detail rows to LAN displays.
// Each accepted GET /snapshot advances an independent sequence counter so polling devices
// recognize fresh deliveries while Age reflects the real age of the last successful acquisition.
type SnapshotServer struct {
	token string
	now   func() time.Time

	mu      sync.Mutex
	latest  protocol.Frame
	updated time.Time
	has     bool
	seq     uint32
}

// New constructs an authenticated SnapshotServer guarded by Bearer token.
func New(token string) *SnapshotServer {
	return &SnapshotServer{
		token: token,
		now:   time.Now,
	}
}

// Publish records the latest frame acquired at now. Only successful acquisitions (frame.OK)
// reset the freshness timestamp; failed polls keep Age advancing over the last-known-good data.
func (s *SnapshotServer) Publish(frame protocol.Frame, now time.Time) {
	s.mu.Lock()
	defer s.mu.Unlock()

	s.latest = frame
	if frame.OK {
		s.updated = now
	}
	s.has = true
}

// ServeHTTP handles authenticated GET /snapshot (v3 NDJSON) and GET /details (JSON) requests.
func (s *SnapshotServer) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")

	if r.Method != http.MethodGet {
		http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
		return
	}

	const bearerPrefix = "Bearer "
	token, hasBearer := strings.CutPrefix(r.Header.Get("Authorization"), bearerPrefix)
	if !hasBearer || subtle.ConstantTimeCompare([]byte(token), []byte(s.token)) != 1 {
		http.Error(w, "unauthorized", http.StatusUnauthorized)
		return
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	if !s.has {
		http.Error(w, "no snapshot yet", http.StatusServiceUnavailable)
		return
	}

	switch r.URL.Path {
	case "/details":
		s.serveDetailsLocked(w)
	case "/snapshot":
		s.serveSnapshotLocked(w)
	default:
		http.NotFound(w, r)
	}
}

type detailsPayload struct {
	Agents    []protocol.DisplayRow `json:"agents"`
	Providers []protocol.DisplayRow `json:"providers"`
}

func (s *SnapshotServer) serveDetailsLocked(w http.ResponseWriter) {
	agents := s.latest.Agents
	if agents == nil {
		agents = []protocol.DisplayRow{}
	}
	providers := s.latest.Providers
	if providers == nil {
		providers = []protocol.DisplayRow{}
	}

	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(detailsPayload{
		Agents:    agents,
		Providers: providers,
	})
}

func (s *SnapshotServer) serveSnapshotLocked(w http.ResponseWriter) {
	s.seq++
	frame := s.latest
	frame.Version = protocol.VersionV3
	frame.Seq = s.seq

	if !s.updated.IsZero() {
		nowFn := s.now
		if nowFn == nil {
			nowFn = time.Now
		}
		elapsed := nowFn().Sub(s.updated).Seconds()
		elapsed = math.Max(0, math.Min(math.MaxUint32, elapsed))
		frame.Age = uint32(elapsed)
	}

	data, err := frame.Encode()
	if err != nil {
		http.Error(w, "frame encoding failed", http.StatusInternalServerError)
		return
	}

	w.Header().Set("Content-Type", "application/x-ndjson")
	w.WriteHeader(http.StatusOK)
	_, _ = w.Write(data)
}
