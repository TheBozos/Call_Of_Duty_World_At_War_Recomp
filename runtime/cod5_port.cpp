// Call of Duty: World at War's native port boundary. No hardware execution or interpreter fallback.
//
// Overrides: each registerFunction(0x...) below is listed for bozo-externals by tools/cod5_overrides_list.py, so a direct
// call reaches the port's function. Native instruction sites: each `case 0x...u: // native site` is replaced by this
// handler, inline.
#include "cod5_port.h"
#include "cod5_gs.h"
#include "bozo/ee/dispatcher.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cod5
{
    namespace
    {
        bool nativeInstruction(uint8_t *, R5900Context *, Runtime *, uint32_t pc)
        {
            switch (pc)
            {
            default:
                return false;
            }
        }
    } // namespace

    void install(Runtime &rt, bozo::port::Registry &r, bozo::libs::Libraries &libraries)
    {
        cod5::gs::install(r, libraries, rt.memory.ram(), &rt);
        cod5::installModuleLoads(r);
        r.nativeGraphics(&nativeInstruction);
    }
} // namespace cod5
