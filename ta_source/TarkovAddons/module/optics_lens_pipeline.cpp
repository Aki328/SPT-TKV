#include "common.h"
#include "optics_lens_pipeline.h"

namespace optics::lens {

    scoped_call_timer::scoped_call_timer() : start(qpc_us()) { ++perf_sections().calls; }

    scoped_call_timer::~scoped_call_timer() { perf_sections().total_micros += qpc_us() - start; }

} // namespace optics::lens
