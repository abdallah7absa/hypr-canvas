PLUGIN   = hypr-canvas.so
SRC      = $(wildcard src/*.cpp)
OBJ      = $(SRC:src/%.cpp=build/%.o)
DEP      = $(OBJ:.o=.d)

PKGS     = pixman-1 libdrm hyprland pangocairo libinput libudev wayland-server xkbcommon lua

# Rebuild everything when the Hyprland headers change (after a Hyprland update the old
# build would be refused). Found through pkg-config, so hyprpm's own headers work too.
HYPR_VERSION_H := $(wildcard $(shell pkg-config --variable=prefix hyprland 2>/dev/null)/hyprland/src/version.h)

CXXFLAGS ?= -O2
CXXFLAGS += -fPIC -std=c++2b -Wall -Wno-unused-parameter -Wno-unused-variable \
            -Wno-missing-field-initializers -fno-gnu-unique -MMD -MP \
            $(shell pkg-config --cflags $(PKGS))
LDFLAGS  += -shared $(shell pkg-config --libs pangocairo)

all: $(PLUGIN)

$(PLUGIN): $(OBJ)
	$(CXX) $(LDFLAGS) $^ -o $@

build/%.o: src/%.cpp $(HYPR_VERSION_H) | build
	$(CXX) $(CXXFLAGS) -c $< -o $@

build:
	@mkdir -p build

clean:
	rm -rf build $(PLUGIN)

.PHONY: all clean
-include $(DEP)
