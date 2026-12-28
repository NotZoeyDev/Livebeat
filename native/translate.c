// GLSL -> SPIR-V (glslang) -> MSL or, on Windows, HLSL (SPIRV-Cross).
#include "viz.h"

#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>
#include <spirv_cross/spirv_cross_c.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define strdup _strdup
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static INIT_ONCE glslang_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK glslang_first(INIT_ONCE *once, void *given, void **made) { return glslang_initialize_process(); }
#define glslang_ready() InitOnceExecuteOnce(&glslang_once, glslang_first, NULL, NULL)
enum { BACKEND = SPVC_BACKEND_HLSL };
#else
#include <pthread.h>
static pthread_once_t glslang_once = PTHREAD_ONCE_INIT;
static void glslang_start(void) { glslang_initialize_process(); }
#define glslang_ready() pthread_once(&glslang_once, glslang_start)
enum { BACKEND = SPVC_BACKEND_MSL };
#endif

static bool set_options(spvc_compiler_options options) {
#ifdef _WIN32
    return spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_HLSL_SHADER_MODEL, 50) == SPVC_SUCCESS;
#else
    return spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_VERSION, SPVC_MAKE_MSL_VERSION(3, 0, 0)) == SPVC_SUCCESS
        && spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_ENABLE_DECORATION_BINDING, SPVC_TRUE) == SPVC_SUCCESS;
#endif
}

// GLSL names such as `char` or `plus` are keywords or library functions in Metal. Without debug
// names SPIRV-Cross invents its own, so nothing can collide. Returns the new word count.
static size_t strip_names(uint32_t *words, size_t count) {
    enum { HEADER = 5, OP_NAME = 5, OP_MEMBER_NAME = 6 };
    size_t kept = HEADER;
    for (size_t i = HEADER; i < count;) {
        size_t len = words[i] >> 16;
        uint32_t op = words[i] & 0xffff;
        if (len == 0 || len > count - i) return 0;
        if (op != OP_NAME && op != OP_MEMBER_NAME) {
            memmove(words + kept, words + i, len * sizeof *words);
            kept += len;
        }
        i += len;
    }
    return kept;
}

static uint32_t *to_spirv(const char *glsl, size_t *count) {
    glslang_ready();
    const glslang_input_t input = {
        .language = GLSLANG_SOURCE_GLSL,
        .stage = GLSLANG_STAGE_FRAGMENT,
        .client = GLSLANG_CLIENT_VULKAN,
        .client_version = GLSLANG_TARGET_VULKAN_1_0,
        .target_language = GLSLANG_TARGET_SPV,
        .target_language_version = GLSLANG_TARGET_SPV_1_0,
        .code = glsl,
        .default_version = 450,
        .default_profile = GLSLANG_NO_PROFILE,
        .messages = GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT,
        .resource = glslang_default_resource(),
    };
    uint32_t *words = NULL;
    glslang_program_t *program = NULL;
    glslang_shader_t *shader = glslang_shader_create(&input);
    if (!shader) {
        viz_fail("glslang could not create a shader");
        return NULL;
    }
    if (!glslang_shader_preprocess(shader, &input) || !glslang_shader_parse(shader, &input)) {
        viz_fail("%s", glslang_shader_get_info_log(shader));
        goto done;
    }
    program = glslang_program_create();
    glslang_program_add_shader(program, shader);
    if (!glslang_program_link(program, input.messages)) {
        viz_fail("%s", glslang_program_get_info_log(program));
        goto done;
    }
    glslang_program_SPIRV_generate(program, GLSLANG_STAGE_FRAGMENT);
    size_t size = glslang_program_SPIRV_get_size(program);
    words = malloc(size * sizeof *words);
    if (!words) {
        viz_fail("out of memory");
        goto done;
    }
    glslang_program_SPIRV_get(program, words);
    *count = strip_names(words, size);
    if (*count == 0) {
        viz_fail("glslang produced malformed SPIR-V");
        free(words);
        words = NULL;
    }
done:
    if (program) glslang_program_delete(program);
    glslang_shader_delete(shader);
    return words;
}

char *viz_translate(const char *glsl) {
    size_t count = 0;
    uint32_t *words = to_spirv(glsl, &count);
    if (!words) return NULL;

    char *result = NULL;
    const char *text = NULL;
    spvc_context context = NULL;
    spvc_parsed_ir ir = NULL;
    spvc_compiler compiler = NULL;
    spvc_compiler_options options = NULL;
    if (spvc_context_create(&context) != SPVC_SUCCESS) {
        viz_fail("SPIRV-Cross could not start");
        free(words);
        return NULL;
    }
    if (spvc_context_parse_spirv(context, words, count, &ir) == SPVC_SUCCESS
        && spvc_context_create_compiler(context, BACKEND, ir, SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &compiler) == SPVC_SUCCESS
        && spvc_compiler_create_compiler_options(compiler, &options) == SPVC_SUCCESS
        && set_options(options)
        && spvc_compiler_install_compiler_options(compiler, options) == SPVC_SUCCESS
        && spvc_compiler_rename_entry_point(compiler, "main", "viz_fragment", SpvExecutionModelFragment) == SPVC_SUCCESS
        && spvc_compiler_compile(compiler, &text) == SPVC_SUCCESS) {
        result = strdup(text);
        if (!result) viz_fail("out of memory");
    } else {
        viz_fail("SPIRV-Cross: %s", spvc_context_get_last_error_string(context));
    }
    spvc_context_destroy(context);
    free(words);
    return result;
}
