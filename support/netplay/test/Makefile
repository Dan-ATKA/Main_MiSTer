# x86 tests for the netplay engine (SPEC.md T3). Needs only g++.
#   make        build and run

CXX      ?= g++
CXXFLAGS ?= -std=gnu++14 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined
SRC      := ../netplay_proto.cpp ../netplay_session.cpp test_netplay.cpp

.PHONY: test clean
test: test_netplay
	./test_netplay

test_netplay: $(SRC) ../netplay_proto.h ../netplay_session.h
	$(CXX) $(CXXFLAGS) -o $@ $(SRC)

clean:
	rm -f test_netplay
