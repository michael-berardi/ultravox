/* The three copies of ggml's processor code in libwhisper.a (see build.sh) behind the name the rest of whisper.cpp calls. */
#include "ggml-cpu.h"

ggml_backend_reg_t any_ggml_backend_cpu_reg(void);
ggml_backend_reg_t sse42_ggml_backend_cpu_reg(void);
ggml_backend_reg_t avx2_ggml_backend_cpu_reg(void);

ggml_backend_reg_t ggml_backend_cpu_reg(void) {
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") && __builtin_cpu_supports("f16c") && __builtin_cpu_supports("bmi2")) return avx2_ggml_backend_cpu_reg();
    return __builtin_cpu_supports("sse4.2") ? sse42_ggml_backend_cpu_reg() : any_ggml_backend_cpu_reg();
}
