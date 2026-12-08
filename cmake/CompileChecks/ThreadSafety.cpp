#if defined(OLO_RELEASE)
#define OLO_THREAD_SAFETY_PROBE_RELEASE
#endif

#include "OloEngine/Core/ThreadSafetyAnnotations.h"
#include "OloEngine/Threading/Mutex.h"
#include "OloEngine/Threading/UniqueLock.h"

#if defined(OLO_RELEASE) != defined(OLO_THREAD_SAFETY_PROBE_RELEASE)
#error Thread-safety headers must preserve the build configuration
#endif

namespace
{
    class ThreadSafetyProbe
    {
      public:
        void WriteWithLock()
        {
            OloEngine::FUniqueLock lock(m_Mutex);
            m_Value = 1;
        }

        void WriteWithoutLock()
        {
            m_Value = 1; // expected-warning {{writing variable 'm_Value' requires holding mutex 'm_Mutex' exclusively}}
        }

      private:
        OloEngine::FMutex m_Mutex;
        int m_Value OLO_GUARDED_BY(m_Mutex) = 0;
    };
} // namespace
