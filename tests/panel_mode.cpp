// Host-side test: c++ -std=c++17 -Wall -Wextra -Werror -I kernel tests/panel_mode.cpp -o /tmp/idroid-panel-mode && /tmp/idroid-panel-mode
#include "panel_mode.h"

#include <cassert>
#include <initializer_list>

int main() {
  using idroid::PanelMode;
  PanelMode mode;
  assert(mode.width == 1170 && mode.height == 2532 && mode.ppi() == 460);
  assert(mode.set_size("780x1688"));
  assert(mode.width == 780 && mode.height == 1688 && mode.ppi() == 307);
  assert(mode.set_size("585x1266"));
  assert(mode.width == 585 && mode.height == 1266 && mode.ppi() == 230);
  for (const char* invalid : {"", "0x2532", "1170x0", "1170", "1170x2532junk", " 1170x2532",
                               "-585x1266", "4294967881x1266", "900x1688", "2340x5064"}) {
    assert(!mode.set_size(invalid));
    assert(mode.width == 585 && mode.height == 1266);
  }
  assert(mode.set_size("1170x2532"));
  assert(mode.ppi() == 460);
}
