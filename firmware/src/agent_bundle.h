#pragma once
#include <Arduino.h>
#include <string.h>

// The portable agents and their installers, held in flash so the CYD can hand
// them to a new computer with nothing else to carry. The data is generated at
// build time by tools/embed_agents.py from host-agent/portable.
//
//   setup.ps1 / setup.sh        what a new computer runs once
//   cyd-agent.ps1 / cyd-agent.sh   what the installer puts there

struct BundleFile {
  const char* name;
  const char* data;
  size_t size;
};

extern const BundleFile kBundle[];
extern const int kBundleCount;

inline const BundleFile* bundleFind(const char* name) {
  for (int i = 0; i < kBundleCount; ++i) {
    if (strcmp(kBundle[i].name, name) == 0) return &kBundle[i];
  }
  return nullptr;
}
