/* The small functions of <math.h> that the executor calls for every vertex, in place instead of as calls into the C
 * library: mingw-w64's are calls that make further calls (fminf asks isnanf twice), a third of the thread's work. The
 * results are the library's, bit for bit, for every input. Include after <math.h>. */
#ifndef NV2A_FAST_MATH_H
#define NV2A_FAST_MATH_H
#if defined(__GNUC__) && defined(__x86_64__)
#include <emmintrin.h>
#include <math.h>
static inline float nv2a_minf(float a, float b) { return a != a ? b : b != b ? a : b < a ? b : a; }
static inline float nv2a_maxf(float a, float b) { return a != a ? b : b != b ? a : b > a ? b : a; }
static inline float nv2a_sqrtf(float a) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(a))); }
static inline float nv2a_floorf(float a)
{
    float t;
    if (!(__builtin_fabsf(a) < 8388608.0f)) return a;           /* whole already, infinite or not a number */
    t = (float)(int)a;
    if (t > a) t -= 1.0f;
    return __builtin_copysignf(t, a);                           /* -0 stays -0 */
}
static inline float nv2a_ceilf(float a) { return -nv2a_floorf(-a); }
#undef fminf
#undef fmaxf
#undef sqrtf
#undef floorf
#undef ceilf
#undef isinf
#undef isnan
#define fminf  nv2a_minf
#define fmaxf  nv2a_maxf
#define sqrtf  nv2a_sqrtf
#define floorf nv2a_floorf
#define ceilf  nv2a_ceilf
#define isinf  __builtin_isinf
#define isnan  __builtin_isnan
#endif
#endif
