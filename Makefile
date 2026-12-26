# make                 build/fruittube.elf (needs FruitBasket running on the console)
# make release         build/install-fruittube.elf, the installer
# make send PS5=<ip>   send build/fruittube.elf to the console's ELF loader
# make test            PC tests: JSON and playlist reading, the server rules, and the whole app on made-up servers
# make live            PC check: the real app on the real servers (search, Trending, a video), about a minute
# make test-player     PC test of the player (see README)
# The FFmpeg libraries come first, once: sh tools/ffmpeg-libs.sh ps5
# On Windows: build.ps1 runs these in Docker.
APP := fruittube
# FFmpeg's H.264 + AAC decoders for the phone (static, LGPL): sh tools/ffmpeg-libs.sh ps5
FF := build/ffmpeg/ps5
# the Video page (1) is the live page: its picture (slot 0) is repainted up to 30 times a second
APP_CFLAGS := -DPHONE_LIVE_PAGE=1 -I$(FF)/include
APP_SRCS := net.c video/player.c video/bc7.c video/ffstub.c
APP_LIBS := -L$(FF)/lib -lavformat -lavcodec -lswscale -lswresample -lavutil -lSceNet -lSceSsl -lSceHttp -lpthread
# make test (the SDK's target) runs our PC test of the reading code
APP_TEST := test-pc
# FruitBasket's source (its SDK builds the app): a clone next to this folder, or FRUITBASKET=/path/to/FruitBasket
FRUITBASKET ?= ../FruitBasket
ifeq ($(wildcard $(FRUITBASKET)/sdk/app.mk),)
$(error FruitBasket not found at $(FRUITBASKET): git clone --branch v0.3.4 https://github.com/hadobedo/FruitBasket next to this folder, or set FRUITBASKET=)
endif
export FRUITBASKET
include $(FRUITBASKET)/sdk/app.mk
$(B)/$(APP).elf: parse.h servers.h net.h video/player.h video/bc7.h

# PC test of the JSON reading (parse.h) against saved answers in testdata/
test-parse:
	mkdir -p build && cc -fsanitize=address,undefined -g -O1 -Wall -Wno-unused-function -o build/test_parse test_parse.c && build/test_parse
# PC test of the whole app on FruitBasket's desktop phone; its parts are independent and run side by side
APP_TESTS := automatic picker kept file back
PC_FLAGS := -std=gnu11 -fsanitize=address,undefined -g -O1 -Wall -Wno-unused-function -Wno-format-truncation -Wno-dangling-pointer -DPHONE_LIVE_PAGE=1 -I. -I$(RT) -I$(B) -I$(DESKTOP) \
  -Dphone_pref_text=test_pref_text -Dphone_pref_set_text=test_pref_set_text -Dtime=test_time
$(B)/test_app: test_app.c app.c servers.h parse.h net.h $(LAYOUT_OUTPUTS)
	cc $(PC_FLAGS) -c -o $(B)/pc_app.o app.c
	cc $(PC_FLAGS) -c -o $(B)/pc_test.o test_app.c
	cc $(filter-out -D%,$(PC_FLAGS)) -DPHONE_LIVE_PAGE=1 -o $@ $(DESKTOP)/phone.c $(B)/pc_app.o $(B)/pc_test.o -pthread
test-app-%: $(B)/test_app
	@rm -rf $(B)/run-$* && mkdir -p $(B)/run-$* && cd $(B)/run-$* && ../test_app $* 2> log.txt || { tail -n 40 log.txt; exit 1; }
test-pc: test-parse $(addprefix test-app-,$(APP_TESTS))
	@echo "all tests passed"
.PHONY: test-parse test-pc

# PC check on the real servers (needs curl and tools/ffmpeg-libs.sh pc). dead: with a server that doesn't exist in front
LIVE_FLAGS := -std=gnu11 -g -O2 -Wall -Wno-unused-function -Wno-format-truncation -Wno-dangling-pointer -DPHONE_LIVE_PAGE=1 -I. -I$(RT) -I$(B) -I$(DESKTOP) -Ibuild/ffmpeg/pc/include
LIVE_SRCS := $(DESKTOP)/phone.c app.c test_live.c video/player.c video/bc7.c video/ffstub.c
LIVE_LIBS := -Lbuild/ffmpeg/pc/lib -lavformat -lavcodec -lswscale -lswresample -lavutil -lm -lpthread
$(B)/test_live $(B)/test_live_dead: test_live.c app.c servers.h parse.h net.h $(LAYOUT_OUTPUTS)
	cc $(LIVE_FLAGS) $(if $(findstring dead,$@),-DSERVERS_TEST_FIRST='"https://fruittube-test.invalid"') -o $@ $(LIVE_SRCS) $(LIVE_LIBS)
live-dead: $(B)/test_live_dead
	@$(B)/test_live_dead dead 2> $(B)/live-dead.log || { tail -n 30 $(B)/live-dead.log; exit 1; }
live-%: $(B)/test_live
	@$(B)/test_live $* 2> $(B)/live-$*.log || { tail -n 30 $(B)/live-$*.log; exit 1; }
live: live-list live-video live-dead live-check live-broadcast
.PHONY: live live-dead

# PC test of the player (video/player.c, video/bc7.c) on build/testmedia/video.mp4 + audio.m4a; needs tools/ffmpeg-libs.sh pc
FF_PC := build/ffmpeg/pc
test-player:
	mkdir -p build && cc -fsanitize=address,undefined -g -O1 -Wall -I$(FF_PC)/include -o build/test_player test_player.c video/player.c video/bc7.c video/ffstub.c \
	  -L$(FF_PC)/lib -lavformat -lavcodec -lswscale -lswresample -lavutil -lm -lpthread && build/test_player
.PHONY: test-player
