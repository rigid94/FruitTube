# make                 build/fruittube.elf (needs FruitBasket running on the console)
# make release         build/install-fruittube.elf, the installer
# make send PS5=<ip>   send build/fruittube.elf to the console's ELF loader
# make test            PC test of the JSON and playlist reading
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
APP_TEST := test-parse
# FruitBasket's source (its SDK builds the app): a clone next to this folder, or FRUITBASKET=/path/to/FruitBasket
FRUITBASKET ?= ../FruitBasket
ifeq ($(wildcard $(FRUITBASKET)/sdk/app.mk),)
$(error FruitBasket not found at $(FRUITBASKET): git clone --branch v0.3.4 https://github.com/hadobedo/FruitBasket next to this folder, or set FRUITBASKET=)
endif
export FRUITBASKET
include $(FRUITBASKET)/sdk/app.mk
$(B)/$(APP).elf: parse.h net.h video/player.h video/bc7.h

# PC test of the JSON reading (parse.h) against saved answers in testdata/
test-parse:
	mkdir -p build && cc -fsanitize=address,undefined -g -O1 -Wall -o build/test_parse test_parse.c && build/test_parse
.PHONY: test-parse

# PC test of the player (video/player.c, video/bc7.c) on build/testmedia/video.mp4 + audio.m4a; needs tools/ffmpeg-libs.sh pc
FF_PC := build/ffmpeg/pc
test-player:
	mkdir -p build && cc -fsanitize=address,undefined -g -O1 -Wall -I$(FF_PC)/include -o build/test_player test_player.c video/player.c video/bc7.c video/ffstub.c \
	  -L$(FF_PC)/lib -lavformat -lavcodec -lswscale -lswresample -lavutil -lm -lpthread && build/test_player
.PHONY: test-player
