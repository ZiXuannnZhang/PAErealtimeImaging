#pragma once
#include <QString>
#include <functional>
namespace paimage::scan {
struct Target { QString dir, identity; quint64 generation=0; };
using Resolve=std::function<Target(quint64,quint64)>;
}
