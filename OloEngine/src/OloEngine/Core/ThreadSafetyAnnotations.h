#pragma once

// Clang and clang-cl check these contracts during compilation. Other compilers
// see the same declarations without attributes.
#if defined(__clang__)
#define OLO_CAPABILITY(Name) __attribute__((capability(Name)))
#define OLO_SCOPED_CAPABILITY __attribute__((scoped_lockable))
#define OLO_GUARDED_BY(Lock) __attribute__((guarded_by(Lock)))
#define OLO_PT_GUARDED_BY(Lock) __attribute__((pt_guarded_by(Lock)))
#define OLO_REQUIRES(...) __attribute__((requires_capability(__VA_ARGS__)))
#define OLO_ACQUIRE(...) __attribute__((acquire_capability(__VA_ARGS__)))
#define OLO_RELEASE_CAPABILITY(...) __attribute__((release_capability(__VA_ARGS__)))
#define OLO_EXCLUDES(...) __attribute__((locks_excluded(__VA_ARGS__)))
#define OLO_NO_THREAD_SAFETY_ANALYSIS __attribute__((no_thread_safety_analysis))
#else
#define OLO_CAPABILITY(Name)
#define OLO_SCOPED_CAPABILITY
#define OLO_GUARDED_BY(Lock)
#define OLO_PT_GUARDED_BY(Lock)
#define OLO_REQUIRES(...)
#define OLO_ACQUIRE(...)
#define OLO_RELEASE_CAPABILITY(...)
#define OLO_EXCLUDES(...)
#define OLO_NO_THREAD_SAFETY_ANALYSIS
#endif
