#pragma once

#include "records.hpp"

namespace ktc::steps {
// Pure replay. Only samples marked with the commanded step belong to the load.
[[nodiscard]] QJsonObject analyze(const Samples &rows,int workerCpu=-1);
}
