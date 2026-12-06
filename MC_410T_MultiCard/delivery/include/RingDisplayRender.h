#pragma once

#include <QImage>
#include <array>
#include "RingDisplayMapping.h"

class QThreadPool;

namespace ringdisplay {

QImage renderFrame(const float *buf, int dn, double lo, double hi,
                   const RowSpan *maskRows = nullptr);
std::array<QImage, 2> renderPair(const float *dualPlane, int dn,
                                double lo1, double hi1, double lo2, double hi2,
                                const RowSpan *maskRows = nullptr, QThreadPool *auxPool = nullptr);

} // namespace ringdisplay
