# FS Dashboard — C++ 版构建 (SDL2 + SocketCAN)
# 依赖: sudo apt install libsdl2-dev libsdl2-ttf-dev
CXX      = g++
CXXFLAGS = -O2 -std=c++17 -Wall -Wextra
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 SDL2_ttf)
SDL_LIBS   := $(shell pkg-config --libs sdl2 SDL2_ttf)

TARGETS = dashboard can_sim test_bench lap_timer can_protocol_test car_state_test

all: $(TARGETS)

dashboard: endurance_ui.h dashboard.cpp can_protocol.cpp car_state.cpp energy.cpp can_protocol.h car_state.h energy.h
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) -o $@ dashboard.cpp can_protocol.cpp car_state.cpp energy.cpp $(SDL_LIBS) -pthread

test_bench: test_bench.cpp can_protocol.cpp can_protocol.h
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) -o $@ test_bench.cpp can_protocol.cpp $(SDL_LIBS) -pthread

can_sim: can_sim.cpp can_protocol.cpp can_protocol.h
	$(CXX) $(CXXFLAGS) -o $@ can_sim.cpp can_protocol.cpp

lap_timer: lap_timer.cpp
	$(CXX) $(CXXFLAGS) -o $@ lap_timer.cpp

can_protocol_test: can_protocol.cpp can_protocol.h
	$(CXX) $(CXXFLAGS) -DSELF_TEST -o $@ can_protocol.cpp

car_state_test: car_state_test.cpp car_state.cpp can_protocol.cpp energy.cpp car_state.h can_protocol.h energy.h
	$(CXX) $(CXXFLAGS) -o $@ car_state_test.cpp car_state.cpp can_protocol.cpp energy.cpp

test: can_protocol_test car_state_test
	./can_protocol_test && ./car_state_test

clean:
	rm -f $(TARGETS)

.PHONY: all test clean

