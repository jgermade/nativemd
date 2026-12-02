# Makefile - shortcuts for nativemd development; CMake does the building.
#
#   make install  (make i)       system dependencies (compiler, CMake, Ninja, Python, Lua, SDL2...)
#   make build                   the engine, tools and tests into $(BUILD)
#   make test                    build, then run the tests
#   make up.sonic1 [INTERNAL=VERSION]  play the Sonic 1 client built against this checkout (make up: the same)
#   make up.sonic2 [INTERNAL=VERSION]  play Sonic 2 (its ROM rebuilt by the client; original code until it has C)
#                                (VERSION: auto (default: this branch if nativemd-internal has it, else main),
#                                 main, latest, vX.Y.Z, same = this branch, or a branch name;
#                                 git:VERSION clones / fetches over SSH, e.g. INTERNAL=git:same;
#                                 UP_ARGS="--scale 4 --fullscreen" for the player's options)
#   make clean                   remove $(BUILD)

BUILD    ?= build
INTERNAL ?= auto

.PHONY: help install i build test up up.sonic1 up.sonic2 clean

help:
	@sed -n '2,12p' Makefile | sed 's/^# \{0,1\}//'

install:
	tools/install_deps.sh

i: install

build:
	cmake -S . -B $(BUILD) -G Ninja
	cmake --build $(BUILD)

test: build
	ctest --test-dir $(BUILD) --output-on-failure

up: up.sonic1

up.sonic1:
	tools/up.sh sonic1 $(INTERNAL)

up.sonic2:
	tools/up.sh sonic2 $(INTERNAL)

clean:
	rm -rf $(BUILD)
