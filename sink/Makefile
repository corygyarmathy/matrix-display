# Builds matrix-display-sink, which needs nothing but libc and Linux headers.
# CXX comes from the environment, so a cross stdenv's prefixed compiler is
# used when Nix sets it.
#
#   make                          the sink
#   make check                    the unit tests
#   make matrix-display-sink-fake the sink with a fake display, for the Go
#                                 round-trip test

PREFIX ?= /usr/local

CXXFLAGS ?= -O2
# Off by default, so a newer compiler's warnings never break a consumer's
# build; this repo's own builds, CI and dev shell set WERROR=-Werror.
WERROR ?=
CXXFLAGS += -std=c++17 -Wall -Wextra $(WERROR)

CORE = activation.o curve.o dither.o protocol.o signals.o sink.o

matrix-display-sink: main.o colorlight.o $(CORE)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

matrix-display-sink-fake: fake_main.o $(CORE)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

sink-test: test.o colorlight.o $(CORE)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

check: sink-test
	./sink-test

install: matrix-display-sink
	install -D -m 755 matrix-display-sink $(DESTDIR)$(PREFIX)/bin/matrix-display-sink

install-fake: matrix-display-sink-fake
	install -D -m 755 matrix-display-sink-fake $(DESTDIR)$(PREFIX)/bin/matrix-display-sink-fake

clean:
	rm -f matrix-display-sink matrix-display-sink-fake sink-test *.o *.d

# Header dependencies, so editing a header rebuilds what includes it.
CXXFLAGS += -MMD -MP
-include $(wildcard *.d)

.PHONY: check install install-fake clean
