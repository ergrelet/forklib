#pragma once

#ifndef __cplusplus
#include <stdbool.h>
#endif

// Settings for tweaking the forking behavior.
typedef struct _ForkSettings {
  // Notify CSR subsystem, from the parent, that a new child process has been
  // created.
  bool notify_csrss_from_parent;
  // Restore standard IO (e.g., stdin, stdout, stderr) in the child process, by
  // attaching it to a new console. This applies even if the parent's standard IO
  // is redirected.
  // This makes forking several times slower, avoid enabling it when fuzzing.
  bool restore_stdio;
} ForkSettings;
