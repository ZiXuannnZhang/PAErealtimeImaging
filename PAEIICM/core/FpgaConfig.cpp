#include "FpgaConfig.h"
namespace paf8
{
ControlConfig ControlConfig::makeDefault()
{
    ControlConfig c;
    c.channels[0].widthUs = 10;
    for (int g : {3, 5})
    {
        c.channels[g].widthUs = 50;
        c.channels[g].delayUs = 0;
    }
    return c;
}
bool ControlConfig::channelActive(int g) const
{
    return (g == 0 && switches.motor) || (g == 7 && switches.daq) ||
           (switches.laser && (((g == 3 || g == 4) && switches.laser1) ||
                               ((g == 5 || g == 6) && switches.laser2)));
}
} // namespace paf8
