# syntax=docker/dockerfile:1
# Multi-stage container build for magpie-adapter.
# Build from repository root:
#   docker build -f deploy/Dockerfile -t magpie-adapter:local .

FROM --platform=$BUILDPLATFORM golang:1.25-bookworm AS build

ARG TARGETOS=linux
ARG TARGETARCH

WORKDIR /src/adapter
COPY adapter/go.mod ./
RUN go mod download
COPY adapter/ ./

RUN CGO_ENABLED=0 GOOS=${TARGETOS} GOARCH=${TARGETARCH} \
    go build -trimpath -ldflags="-s -w" \
    -o /out/magpie-adapter ./cmd/magpie-adapter

FROM gcr.io/distroless/static-debian12:nonroot

COPY --from=build /out/magpie-adapter /usr/local/bin/magpie-adapter

EXPOSE 3470
USER nonroot:nonroot

ENTRYPOINT ["/usr/local/bin/magpie-adapter"]
CMD ["--listen", ":3470", "--interval", "3s"]
