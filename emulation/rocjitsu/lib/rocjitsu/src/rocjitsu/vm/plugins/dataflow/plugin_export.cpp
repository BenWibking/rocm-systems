// SPDX-License-Identifier: MIT

#include "rocjitsu/vm/plugins/dataflow/plugin.h"
#include "rocjitsu/vm/plugins/plugin_exports.h"

ROCJITSU_DEFINE_PLUGIN(rocjitsu::plugins::dataflow::DataflowPlugin, "dataflow",
                       R"({"kernel_filter": {"type": "string", "default": ""},
                           "outdir": {"type": "string", "default": "."},
                           "trace_pc": {"type": "string", "default": ""},
                           "trace_dispatch_nth": {"type": "string", "default": ""},
                           "memtrace_dispatch_nth": {"type": "string", "default": ""}})")
