# x86 tests for the netplay engine and its MiSTer glue (SPEC.md T3). Needs g++.
#   make        engine tests, then host+join over real UDP on localhost

CXX      ?= g++
CXXFLAGS ?= -std=gnu++14 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined
ROOT     := ../../..
ENGINE   := ../netplay_proto.cpp ../netplay_session.cpp
HDRS     := ../netplay_proto.h ../netplay_session.h fake_fpga.h

.PHONY: test clean
test: test_netplay test_rfu test_rfu_link test_ne2000 test_eth_link udp_harness
	./test_netplay
	./test_ne2000
	./test_eth_link
	./test_rfu
	./test_rfu_link
	./run_udp_test.sh
	NP_OSD=1 ./run_udp_test.sh
	NP_SYSTEM=snes ./run_udp_test.sh
	NP_SYSTEM=snes NP_OSD=1 ./run_udp_test.sh
	NP_SYSTEM=gb2p ./run_udp_test.sh
	NP_SYSTEM=gb2p NP_TWO=1 ./run_udp_test.sh
	NP_SYSTEM=gb2p NP_TWO=1 NP_OSD=1 ./run_udp_test.sh
	NP_SYSTEM=arcade ./run_udp_test.sh
	NP_SYSTEM=arcade NP_OSD=1 ./run_udp_test.sh
	NP_SYSTEM=arcade NP_OSD=1 NP_OSD_STEPS=1 ./run_udp_test.sh
	NP_SYSTEM=gba ./run_udp_test.sh
	NP_SYSTEM=neogeo ./run_udp_test.sh
	NP_SYSTEM=neogeo NP_OSD=1 NP_NEO_RAN=1 ./run_udp_test.sh
	NP_SYSTEM=neogeo NP_NEO_SPLIT_JOIN=1 ./run_udp_test.sh
	NP_SYSTEM=neogeo NP_ROMSALT=5 NP_EXPECT="Different ROM set" ./run_udp_test.sh
	NP_SYSTEM=neogeo NP_BIOSSALT=7 NP_EXPECT="Different BIOS files" ./run_udp_test.sh
	NP_SYSTEM=ao486 ./run_udp_test.sh
	NP_SYSTEM=ao486 NP_OSD=1 ./run_udp_test.sh
	NP_SYSTEM=ao486 NP_OSD=1 NP_AO486_NET_OFF=1 ./run_udp_test.sh
	NP_SYSTEM=ao486 NP_OSD=1 NP_AO486_REPAIR=join ./run_udp_test.sh
	@srv=../../../../server/build/netplay-server-linux-amd64; \
	if [ -x $$srv ]; then srv=$$(cd $$(dirname $$srv) && pwd)/$$(basename $$srv); \
	  NP_SERVER_BIN=$$srv ./run_udp_test.sh && \
	  NP_SERVER_BIN=$$srv NP_DIRECT=no ./run_udp_test.sh && \
	  NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 ./run_udp_test.sh && \
	  NP_SERVER_BIN=$$srv NP_SAV=1 ./run_udp_test.sh && \
	  NP_SYSTEM=snes NP_SERVER_BIN=$$srv ./run_udp_test.sh && \
	  NP_SYSTEM=snes NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 ./run_udp_test.sh && \
	  NP_SYSTEM=snes NP_SERVER_BIN=$$srv NP_SAV=1 ./run_udp_test.sh && \
	  NP_SYSTEM=gb2p NP_SERVER_BIN=$$srv ./run_udp_test.sh && \
	  NP_SYSTEM=gb2p NP_TWO=1 NP_SERVER_BIN=$$srv ./run_udp_test.sh && \
	  NP_SYSTEM=gb2p NP_TWO=1 NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 ./run_udp_test.sh && \
	  NP_SYSTEM=gb2p NP_TWO=1 NP_SERVER_BIN=$$srv NP_SAV=1 ./run_udp_test.sh && \
	  NP_SYSTEM=arcade NP_SERVER_BIN=$$srv ./run_udp_test.sh && \
	  NP_SYSTEM=arcade NP_SERVER_BIN=$$srv NP_MENU=1 ./run_udp_test.sh && \
	  NP_SYSTEM=arcade NP_SERVER_BIN=$$srv NP_INCORE=1 NP_DECOY=1 ./run_udp_test.sh && \
	  NP_SYSTEM=arcade NP_SERVER_BIN=$$srv NP_DECOY=1 ./run_udp_test.sh && \
	  NP_SYSTEM=arcade NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 ./run_udp_test.sh && \
	  NP_SYSTEM=arcade NP_SERVER_BIN=$$srv NP_DIRECT=no NP_AUTOJOIN=1 ./run_udp_test.sh && \
	  NP_SYSTEM=gba NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 ./run_udp_test.sh && \
	  NP_SYSTEM=gba NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_DIRECT=no ./run_udp_test.sh && \
	  NP_SYSTEM=gba NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_GBA_RELOAD=host ./run_udp_test.sh && \
	  NP_SYSTEM=gba NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_GBA_RELOAD=join ./run_udp_test.sh && \
	  NP_SYSTEM=neogeo NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 ./run_udp_test.sh && \
	  NP_SYSTEM=neogeo NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_OSD=1 NP_NEO_RAN=1 ./run_udp_test.sh && \
	  NP_SYSTEM=ao486 NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 ./run_udp_test.sh && \
	  NP_SYSTEM=ao486 NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_DIRECT=no ./run_udp_test.sh && \
	  NP_SYSTEM=ao486 NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_OSD=1 NP_AO486_REPAIR=host ./run_udp_test.sh && \
	  NP_SYSTEM=ao486 NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_OSD=1 NP_AO486_REPAIR=join ./run_udp_test.sh && \
	  NP_SYSTEM=ao486 NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_AO486_PLAYERS=3 ./run_udp_test.sh && \
	  NP_SYSTEM=ao486 NP_SERVER_BIN=$$srv NP_AUTOJOIN=1 NP_OSD=1 NP_AO486_REPAIR=host NP_AO486_RELOAD=1 ./run_udp_test.sh; \
	else echo "SKIP udp (server): build it with server/build.sh"; fi

test_eth_link: test_eth_link.cpp ../eth_link.cpp ../eth_link.h ../netplay_session.h
	$(CXX) $(CXXFLAGS) -o $@ test_eth_link.cpp ../eth_link.cpp

test_ne2000: test_ne2000.cpp ../ne2000.cpp ../ne2000.h
	$(CXX) $(CXXFLAGS) -o $@ test_ne2000.cpp

test_netplay: $(ENGINE) test_netplay.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -o $@ $(ENGINE) test_netplay.cpp

# T3w: the emulated GBA Wireless Adapter (SPEC.md 13.6)
test_rfu: test_rfu.cpp ../rfu.cpp ../rfu.h
	$(CXX) $(CXXFLAGS) -o $@ test_rfu.cpp ../rfu.cpp

test_rfu_link: test_rfu_link.cpp ../rfu_link.cpp ../rfu_link.h ../netplay_session.h
	$(CXX) $(CXXFLAGS) -o $@ test_rfu_link.cpp ../rfu_link.cpp

# The real netplay.cpp, with MiSTer functions stubbed in udp_harness.cpp.
md5.o: $(ROOT)/lib/md5/md5.c
	$(CC) -O1 -g -fsanitize=address,undefined -c -o $@ $<

RFU := ../rfu.cpp ../rfu_mailbox.cpp ../rfu_link.cpp ../eth_link.cpp
udp_harness: $(ENGINE) $(RFU) ../netplay.cpp ../netplay.h udp_harness.cpp $(HDRS) md5.o
	$(CXX) $(CXXFLAGS) -Wno-psabi -D_FILE_OFFSET_BITS=64 -I$(ROOT) -I$(ROOT)/lib/md5 \
	  -o $@ $(ENGINE) $(RFU) ../netplay.cpp udp_harness.cpp md5.o -lpthread

clean:
	rm -f test_netplay test_rfu test_rfu_link test_ne2000 test_eth_link udp_harness md5.o
