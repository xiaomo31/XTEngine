#include "engine/renderer/passes/gpu_driven_culler.h"
#include "engine/renderer/generated/compiled_shaders.h"

#include <algorithm>
#include <array>
#include <vector>

namespace renderer::gpu_driven {
namespace {

// 经 glslangValidator + spirv-val 验证的 SPIR-V 1.0 Compute Culling 着色器 (local_size_x = 64)
static constexpr uint32_t kCullCompSpv[] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x000000A9u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0006000Bu, 0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu,
    0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0006000Fu, 0x00000005u,
    0x00000004u, 0x6E69616Du, 0x00000000u, 0x0000000Bu, 0x00060010u, 0x00000004u,
    0x00000011u, 0x00000040u, 0x00000001u, 0x00000001u, 0x00040047u, 0x0000000Bu,
    0x0000000Bu, 0x0000001Cu, 0x00040047u, 0x00000014u, 0x00000006u, 0x00000010u,
    0x00030047u, 0x00000016u, 0x00000002u, 0x00050048u, 0x00000016u, 0x00000000u,
    0x00000023u, 0x00000000u, 0x00050048u, 0x00000016u, 0x00000001u, 0x00000023u,
    0x00000060u, 0x00040047u, 0x00000018u, 0x00000021u, 0x00000000u, 0x00040047u,
    0x00000018u, 0x00000022u, 0x00000000u, 0x00050048u, 0x00000026u, 0x00000000u,
    0x00000023u, 0x00000000u, 0x00050048u, 0x00000026u, 0x00000001u, 0x00000023u,
    0x00000010u, 0x00050048u, 0x00000026u, 0x00000002u, 0x00000023u, 0x00000020u,
    0x00050048u, 0x00000026u, 0x00000003u, 0x00000023u, 0x00000024u, 0x00050048u,
    0x00000026u, 0x00000004u, 0x00000023u, 0x00000028u, 0x00050048u, 0x00000026u,
    0x00000005u, 0x00000023u, 0x0000002Cu, 0x00040047u, 0x00000027u, 0x00000006u,
    0x00000030u, 0x00030047u, 0x00000028u, 0x00000003u, 0x00040048u, 0x00000028u,
    0x00000000u, 0x00000018u, 0x00050048u, 0x00000028u, 0x00000000u, 0x00000023u,
    0x00000000u, 0x00030047u, 0x0000002Au, 0x00000018u, 0x00040047u, 0x0000002Au,
    0x00000021u, 0x00000001u, 0x00040047u, 0x0000002Au, 0x00000022u, 0x00000000u,
    0x00050048u, 0x00000085u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u,
    0x00000085u, 0x00000001u, 0x00000023u, 0x00000004u, 0x00050048u, 0x00000085u,
    0x00000002u, 0x00000023u, 0x00000008u, 0x00050048u, 0x00000085u, 0x00000003u,
    0x00000023u, 0x0000000Cu, 0x00050048u, 0x00000085u, 0x00000004u, 0x00000023u,
    0x00000010u, 0x00050048u, 0x00000085u, 0x00000005u, 0x00000023u, 0x00000014u,
    0x00050048u, 0x00000085u, 0x00000006u, 0x00000023u, 0x00000018u, 0x00050048u,
    0x00000085u, 0x00000007u, 0x00000023u, 0x0000001Cu, 0x00040047u, 0x00000086u,
    0x00000006u, 0x00000020u, 0x00030047u, 0x00000087u, 0x00000003u, 0x00050048u,
    0x00000087u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u, 0x00000089u,
    0x00000021u, 0x00000002u, 0x00040047u, 0x00000089u, 0x00000022u, 0x00000000u,
    0x00030047u, 0x000000A2u, 0x00000003u, 0x00050048u, 0x000000A2u, 0x00000000u,
    0x00000023u, 0x00000000u, 0x00040047u, 0x000000A4u, 0x00000021u, 0x00000003u,
    0x00040047u, 0x000000A4u, 0x00000022u, 0x00000000u, 0x00040047u, 0x000000A8u,
    0x0000000Bu, 0x00000019u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
    0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x00040020u,
    0x00000007u, 0x00000007u, 0x00000006u, 0x00040017u, 0x00000009u, 0x00000006u,
    0x00000003u, 0x00040020u, 0x0000000Au, 0x00000001u, 0x00000009u, 0x0004003Bu,
    0x0000000Au, 0x0000000Bu, 0x00000001u, 0x0004002Bu, 0x00000006u, 0x0000000Cu,
    0x00000000u, 0x00040020u, 0x0000000Du, 0x00000001u, 0x00000006u, 0x00030016u,
    0x00000011u, 0x00000020u, 0x00040017u, 0x00000012u, 0x00000011u, 0x00000004u,
    0x0004002Bu, 0x00000006u, 0x00000013u, 0x00000006u, 0x0004001Cu, 0x00000014u,
    0x00000012u, 0x00000013u, 0x00040017u, 0x00000015u, 0x00000006u, 0x00000004u,
    0x0004001Eu, 0x00000016u, 0x00000014u, 0x00000015u, 0x00040020u, 0x00000017u,
    0x00000002u, 0x00000016u, 0x0004003Bu, 0x00000017u, 0x00000018u, 0x00000002u,
    0x00040015u, 0x00000019u, 0x00000020u, 0x00000001u, 0x0004002Bu, 0x00000019u,
    0x0000001Au, 0x00000001u, 0x00040020u, 0x0000001Bu, 0x00000002u, 0x00000006u,
    0x00020014u, 0x0000001Eu, 0x0008001Eu, 0x00000023u, 0x00000012u, 0x00000012u,
    0x00000006u, 0x00000006u, 0x00000019u, 0x00000006u, 0x00040020u, 0x00000024u,
    0x00000007u, 0x00000023u, 0x0008001Eu, 0x00000026u, 0x00000012u, 0x00000012u,
    0x00000006u, 0x00000006u, 0x00000019u, 0x00000006u, 0x0003001Du, 0x00000027u,
    0x00000026u, 0x0003001Eu, 0x00000028u, 0x00000027u, 0x00040020u, 0x00000029u,
    0x00000002u, 0x00000028u, 0x0004003Bu, 0x00000029u, 0x0000002Au, 0x00000002u,
    0x0004002Bu, 0x00000019u, 0x0000002Bu, 0x00000000u, 0x00040020u, 0x0000002Du,
    0x00000002u, 0x00000026u, 0x00040020u, 0x00000031u, 0x00000007u, 0x00000012u,
    0x0004002Bu, 0x00000019u, 0x00000036u, 0x00000002u, 0x0004002Bu, 0x00000019u,
    0x00000039u, 0x00000003u, 0x0004002Bu, 0x00000019u, 0x0000003Cu, 0x00000004u,
    0x00040020u, 0x0000003Du, 0x00000007u, 0x00000019u, 0x0004002Bu, 0x00000019u,
    0x00000040u, 0x00000005u, 0x00040017u, 0x00000042u, 0x00000011u, 0x00000003u,
    0x00040020u, 0x00000043u, 0x00000007u, 0x00000042u, 0x00040020u, 0x00000048u,
    0x00000007u, 0x00000011u, 0x0004002Bu, 0x00000006u, 0x0000004Au, 0x00000003u,
    0x00040020u, 0x0000004Du, 0x00000007u, 0x0000001Eu, 0x00030029u, 0x0000001Eu,
    0x0000004Fu, 0x0004002Bu, 0x00000019u, 0x00000057u, 0x00000006u, 0x00040020u,
    0x0000005Bu, 0x00000002u, 0x00000012u, 0x0003002Au, 0x0000001Eu, 0x0000006Au,
    0x000A001Eu, 0x0000006Eu, 0x00000006u, 0x00000006u, 0x00000006u, 0x00000019u,
    0x00000006u, 0x00000006u, 0x00000006u, 0x00000006u, 0x00040020u, 0x0000006Fu,
    0x00000007u, 0x0000006Eu, 0x0004002Bu, 0x00000006u, 0x00000075u, 0x00000001u,
    0x0004002Bu, 0x00000019u, 0x00000083u, 0x00000007u, 0x000A001Eu, 0x00000085u,
    0x00000006u, 0x00000006u, 0x00000006u, 0x00000019u, 0x00000006u, 0x00000006u,
    0x00000006u, 0x00000006u, 0x0003001Du, 0x00000086u, 0x00000085u, 0x0003001Eu,
    0x00000087u, 0x00000086u, 0x00040020u, 0x00000088u, 0x00000002u, 0x00000087u,
    0x0004003Bu, 0x00000088u, 0x00000089u, 0x00000002u, 0x00040020u, 0x0000008Cu,
    0x00000002u, 0x00000085u, 0x00040020u, 0x00000095u, 0x00000002u, 0x00000019u,
    0x0003001Eu, 0x000000A2u, 0x00000006u, 0x00040020u, 0x000000A3u, 0x00000002u,
    0x000000A2u, 0x0004003Bu, 0x000000A3u, 0x000000A4u, 0x00000002u, 0x0004002Bu,
    0x00000006u, 0x000000A7u, 0x00000040u, 0x0006002Cu, 0x00000009u, 0x000000A8u,
    0x000000A7u, 0x00000075u, 0x00000075u, 0x00050036u, 0x00000002u, 0x00000004u,
    0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u, 0x0004003Bu, 0x00000007u,
    0x00000008u, 0x00000007u, 0x0004003Bu, 0x00000024u, 0x00000025u, 0x00000007u,
    0x0004003Bu, 0x00000043u, 0x00000044u, 0x00000007u, 0x0004003Bu, 0x00000048u,
    0x00000049u, 0x00000007u, 0x0004003Bu, 0x0000004Du, 0x0000004Eu, 0x00000007u,
    0x0004003Bu, 0x0000003Du, 0x00000050u, 0x00000007u, 0x0004003Bu, 0x00000031u,
    0x00000059u, 0x00000007u, 0x0004003Bu, 0x0000006Fu, 0x00000070u, 0x00000007u,
    0x00050041u, 0x0000000Du, 0x0000000Eu, 0x0000000Bu, 0x0000000Cu, 0x0004003Du,
    0x00000006u, 0x0000000Fu, 0x0000000Eu, 0x0003003Eu, 0x00000008u, 0x0000000Fu,
    0x0004003Du, 0x00000006u, 0x00000010u, 0x00000008u, 0x00060041u, 0x0000001Bu,
    0x0000001Cu, 0x00000018u, 0x0000001Au, 0x0000000Cu, 0x0004003Du, 0x00000006u,
    0x0000001Du, 0x0000001Cu, 0x000500AEu, 0x0000001Eu, 0x0000001Fu, 0x00000010u,
    0x0000001Du, 0x000300F7u, 0x00000021u, 0x00000000u, 0x000400FAu, 0x0000001Fu,
    0x00000020u, 0x00000021u, 0x000200F8u, 0x00000020u, 0x000100FDu, 0x000200F8u,
    0x00000021u, 0x0004003Du, 0x00000006u, 0x0000002Cu, 0x00000008u, 0x00060041u,
    0x0000002Du, 0x0000002Eu, 0x0000002Au, 0x0000002Bu, 0x0000002Cu, 0x0004003Du,
    0x00000026u, 0x0000002Fu, 0x0000002Eu, 0x00050051u, 0x00000012u, 0x00000030u,
    0x0000002Fu, 0x00000000u, 0x00050041u, 0x00000031u, 0x00000032u, 0x00000025u,
    0x0000002Bu, 0x0003003Eu, 0x00000032u, 0x00000030u, 0x00050051u, 0x00000012u,
    0x00000033u, 0x0000002Fu, 0x00000001u, 0x00050041u, 0x00000031u, 0x00000034u,
    0x00000025u, 0x0000001Au, 0x0003003Eu, 0x00000034u, 0x00000033u, 0x00050051u,
    0x00000006u, 0x00000035u, 0x0000002Fu, 0x00000002u, 0x00050041u, 0x00000007u,
    0x00000037u, 0x00000025u, 0x00000036u, 0x0003003Eu, 0x00000037u, 0x00000035u,
    0x00050051u, 0x00000006u, 0x00000038u, 0x0000002Fu, 0x00000003u, 0x00050041u,
    0x00000007u, 0x0000003Au, 0x00000025u, 0x00000039u, 0x0003003Eu, 0x0000003Au,
    0x00000038u, 0x00050051u, 0x00000019u, 0x0000003Bu, 0x0000002Fu, 0x00000004u,
    0x00050041u, 0x0000003Du, 0x0000003Eu, 0x00000025u, 0x0000003Cu, 0x0003003Eu,
    0x0000003Eu, 0x0000003Bu, 0x00050051u, 0x00000006u, 0x0000003Fu, 0x0000002Fu,
    0x00000005u, 0x00050041u, 0x00000007u, 0x00000041u, 0x00000025u, 0x00000040u,
    0x0003003Eu, 0x00000041u, 0x0000003Fu, 0x00050041u, 0x00000031u, 0x00000045u,
    0x00000025u, 0x0000002Bu, 0x0004003Du, 0x00000012u, 0x00000046u, 0x00000045u,
    0x0008004Fu, 0x00000042u, 0x00000047u, 0x00000046u, 0x00000046u, 0x00000000u,
    0x00000001u, 0x00000002u, 0x0003003Eu, 0x00000044u, 0x00000047u, 0x00060041u,
    0x00000048u, 0x0000004Bu, 0x00000025u, 0x0000002Bu, 0x0000004Au, 0x0004003Du,
    0x00000011u, 0x0000004Cu, 0x0000004Bu, 0x0003003Eu, 0x00000049u, 0x0000004Cu,
    0x0003003Eu, 0x0000004Eu, 0x0000004Fu, 0x0003003Eu, 0x00000050u, 0x0000002Bu,
    0x000200F9u, 0x00000051u, 0x000200F8u, 0x00000051u, 0x000400F6u, 0x00000053u,
    0x00000054u, 0x00000000u, 0x000200F9u, 0x00000055u, 0x000200F8u, 0x00000055u,
    0x0004003Du, 0x00000019u, 0x00000056u, 0x00000050u, 0x000500B1u, 0x0000001Eu,
    0x00000058u, 0x00000056u, 0x00000057u, 0x000400FAu, 0x00000058u, 0x00000052u,
    0x00000053u, 0x000200F8u, 0x00000052u, 0x0004003Du, 0x00000019u, 0x0000005Au,
    0x00000050u, 0x00060041u, 0x0000005Bu, 0x0000005Cu, 0x00000018u, 0x0000002Bu,
    0x0000005Au, 0x0004003Du, 0x00000012u, 0x0000005Du, 0x0000005Cu, 0x0003003Eu,
    0x00000059u, 0x0000005Du, 0x0004003Du, 0x00000012u, 0x0000005Eu, 0x00000059u,
    0x0008004Fu, 0x00000042u, 0x0000005Fu, 0x0000005Eu, 0x0000005Eu, 0x00000000u,
    0x00000001u, 0x00000002u, 0x0004003Du, 0x00000042u, 0x00000060u, 0x00000044u,
    0x00050094u, 0x00000011u, 0x00000061u, 0x0000005Fu, 0x00000060u, 0x00050041u,
    0x00000048u, 0x00000062u, 0x00000059u, 0x0000004Au, 0x0004003Du, 0x00000011u,
    0x00000063u, 0x00000062u, 0x00050081u, 0x00000011u, 0x00000064u, 0x00000061u,
    0x00000063u, 0x0004003Du, 0x00000011u, 0x00000065u, 0x00000049u, 0x0004007Fu,
    0x00000011u, 0x00000066u, 0x00000065u, 0x000500B8u, 0x0000001Eu, 0x00000067u,
    0x00000064u, 0x00000066u, 0x000300F7u, 0x00000069u, 0x00000000u, 0x000400FAu,
    0x00000067u, 0x00000068u, 0x00000069u, 0x000200F8u, 0x00000068u, 0x0003003Eu,
    0x0000004Eu, 0x0000006Au, 0x000200F9u, 0x00000053u, 0x000200F8u, 0x00000069u,
    0x000200F9u, 0x00000054u, 0x000200F8u, 0x00000054u, 0x0004003Du, 0x00000019u,
    0x0000006Cu, 0x00000050u, 0x00050080u, 0x00000019u, 0x0000006Du, 0x0000006Cu,
    0x0000001Au, 0x0003003Eu, 0x00000050u, 0x0000006Du, 0x000200F9u, 0x00000051u,
    0x000200F8u, 0x00000053u, 0x00050041u, 0x00000007u, 0x00000071u, 0x00000025u,
    0x00000036u, 0x0004003Du, 0x00000006u, 0x00000072u, 0x00000071u, 0x00050041u,
    0x00000007u, 0x00000073u, 0x00000070u, 0x0000002Bu, 0x0003003Eu, 0x00000073u,
    0x00000072u, 0x0004003Du, 0x0000001Eu, 0x00000074u, 0x0000004Eu, 0x000600A9u,
    0x00000006u, 0x00000076u, 0x00000074u, 0x00000075u, 0x0000000Cu, 0x00050041u,
    0x00000007u, 0x00000077u, 0x00000070u, 0x0000001Au, 0x0003003Eu, 0x00000077u,
    0x00000076u, 0x00050041u, 0x00000007u, 0x00000078u, 0x00000025u, 0x00000039u,
    0x0004003Du, 0x00000006u, 0x00000079u, 0x00000078u, 0x00050041u, 0x00000007u,
    0x0000007Au, 0x00000070u, 0x00000036u, 0x0003003Eu, 0x0000007Au, 0x00000079u,
    0x00050041u, 0x0000003Du, 0x0000007Bu, 0x00000025u, 0x0000003Cu, 0x0004003Du,
    0x00000019u, 0x0000007Cu, 0x0000007Bu, 0x00050041u, 0x0000003Du, 0x0000007Du,
    0x00000070u, 0x00000039u, 0x0003003Eu, 0x0000007Du, 0x0000007Cu, 0x00050041u,
    0x00000007u, 0x0000007Eu, 0x00000025u, 0x00000040u, 0x0004003Du, 0x00000006u,
    0x0000007Fu, 0x0000007Eu, 0x00050041u, 0x00000007u, 0x00000080u, 0x00000070u,
    0x0000003Cu, 0x0003003Eu, 0x00000080u, 0x0000007Fu, 0x00050041u, 0x00000007u,
    0x00000081u, 0x00000070u, 0x00000040u, 0x0003003Eu, 0x00000081u, 0x0000000Cu,
    0x00050041u, 0x00000007u, 0x00000082u, 0x00000070u, 0x00000057u, 0x0003003Eu,
    0x00000082u, 0x0000000Cu, 0x00050041u, 0x00000007u, 0x00000084u, 0x00000070u,
    0x00000083u, 0x0003003Eu, 0x00000084u, 0x0000000Cu, 0x0004003Du, 0x00000006u,
    0x0000008Au, 0x00000008u, 0x0004003Du, 0x0000006Eu, 0x0000008Bu, 0x00000070u,
    0x00060041u, 0x0000008Cu, 0x0000008Du, 0x00000089u, 0x0000002Bu, 0x0000008Au,
    0x00050051u, 0x00000006u, 0x0000008Eu, 0x0000008Bu, 0x00000000u, 0x00050041u,
    0x0000001Bu, 0x0000008Fu, 0x0000008Du, 0x0000002Bu, 0x0003003Eu, 0x0000008Fu,
    0x0000008Eu, 0x00050051u, 0x00000006u, 0x00000090u, 0x0000008Bu, 0x00000001u,
    0x00050041u, 0x0000001Bu, 0x00000091u, 0x0000008Du, 0x0000001Au, 0x0003003Eu,
    0x00000091u, 0x00000090u, 0x00050051u, 0x00000006u, 0x00000092u, 0x0000008Bu,
    0x00000002u, 0x00050041u, 0x0000001Bu, 0x00000093u, 0x0000008Du, 0x00000036u,
    0x0003003Eu, 0x00000093u, 0x00000092u, 0x00050051u, 0x00000019u, 0x00000094u,
    0x0000008Bu, 0x00000003u, 0x00050041u, 0x00000095u, 0x00000096u, 0x0000008Du,
    0x00000039u, 0x0003003Eu, 0x00000096u, 0x00000094u, 0x00050051u, 0x00000006u,
    0x00000097u, 0x0000008Bu, 0x00000004u, 0x00050041u, 0x0000001Bu, 0x00000098u,
    0x0000008Du, 0x0000003Cu, 0x0003003Eu, 0x00000098u, 0x00000097u, 0x00050051u,
    0x00000006u, 0x00000099u, 0x0000008Bu, 0x00000005u, 0x00050041u, 0x0000001Bu,
    0x0000009Au, 0x0000008Du, 0x00000040u, 0x0003003Eu, 0x0000009Au, 0x00000099u,
    0x00050051u, 0x00000006u, 0x0000009Bu, 0x0000008Bu, 0x00000006u, 0x00050041u,
    0x0000001Bu, 0x0000009Cu, 0x0000008Du, 0x00000057u, 0x0003003Eu, 0x0000009Cu,
    0x0000009Bu, 0x00050051u, 0x00000006u, 0x0000009Du, 0x0000008Bu, 0x00000007u,
    0x00050041u, 0x0000001Bu, 0x0000009Eu, 0x0000008Du, 0x00000083u, 0x0003003Eu,
    0x0000009Eu, 0x0000009Du, 0x0004003Du, 0x0000001Eu, 0x0000009Fu, 0x0000004Eu,
    0x000300F7u, 0x000000A1u, 0x00000000u, 0x000400FAu, 0x0000009Fu, 0x000000A0u,
    0x000000A1u, 0x000200F8u, 0x000000A0u, 0x00050041u, 0x0000001Bu, 0x000000A5u,
    0x000000A4u, 0x0000002Bu, 0x000700EAu, 0x00000006u, 0x000000A6u, 0x000000A5u,
    0x00000075u, 0x0000000Cu, 0x00000075u, 0x000200F9u, 0x000000A1u, 0x000200F8u,
    0x000000A1u, 0x000100FDu, 0x00010038u,
};

// 经 glslangValidator + spirv-val 验证的 SPIR-V 1.0 实例顶点着色器 (gl_InstanceIndex 寻址)
static constexpr uint32_t kInstVertSpv[] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x0000004Cu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0006000Bu, 0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu,
    0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0009000Fu, 0x00000000u,
    0x00000004u, 0x6E69616Du, 0x00000000u, 0x00000014u, 0x00000031u, 0x00000040u,
    0x00000049u, 0x00050048u, 0x0000000Du, 0x00000000u, 0x00000023u, 0x00000000u,
    0x00050048u, 0x0000000Du, 0x00000001u, 0x00000023u, 0x00000010u, 0x00050048u,
    0x0000000Du, 0x00000002u, 0x00000023u, 0x00000020u, 0x00050048u, 0x0000000Du,
    0x00000003u, 0x00000023u, 0x00000024u, 0x00050048u, 0x0000000Du, 0x00000004u,
    0x00000023u, 0x00000028u, 0x00050048u, 0x0000000Du, 0x00000005u, 0x00000023u,
    0x0000002Cu, 0x00040047u, 0x0000000Eu, 0x00000006u, 0x00000030u, 0x00030047u,
    0x0000000Fu, 0x00000003u, 0x00040048u, 0x0000000Fu, 0x00000000u, 0x00000018u,
    0x00050048u, 0x0000000Fu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00030047u,
    0x00000011u, 0x00000018u, 0x00040047u, 0x00000011u, 0x00000021u, 0x00000000u,
    0x00040047u, 0x00000011u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000014u,
    0x0000000Bu, 0x0000002Bu, 0x00040047u, 0x00000031u, 0x0000001Eu, 0x00000000u,
    0x00030047u, 0x0000003Eu, 0x00000002u, 0x00050048u, 0x0000003Eu, 0x00000000u,
    0x0000000Bu, 0x00000000u, 0x00050048u, 0x0000003Eu, 0x00000001u, 0x0000000Bu,
    0x00000001u, 0x00050048u, 0x0000003Eu, 0x00000002u, 0x0000000Bu, 0x00000003u,
    0x00050048u, 0x0000003Eu, 0x00000003u, 0x0000000Bu, 0x00000004u, 0x00040047u,
    0x00000049u, 0x0000001Eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u,
    0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u,
    0x00000007u, 0x00000006u, 0x00000004u, 0x00040015u, 0x00000008u, 0x00000020u,
    0x00000000u, 0x00040015u, 0x00000009u, 0x00000020u, 0x00000001u, 0x0008001Eu,
    0x0000000Au, 0x00000007u, 0x00000007u, 0x00000008u, 0x00000008u, 0x00000009u,
    0x00000008u, 0x00040020u, 0x0000000Bu, 0x00000007u, 0x0000000Au, 0x0008001Eu,
    0x0000000Du, 0x00000007u, 0x00000007u, 0x00000008u, 0x00000008u, 0x00000009u,
    0x00000008u, 0x0003001Du, 0x0000000Eu, 0x0000000Du, 0x0003001Eu, 0x0000000Fu,
    0x0000000Eu, 0x00040020u, 0x00000010u, 0x00000002u, 0x0000000Fu, 0x0004003Bu,
    0x00000010u, 0x00000011u, 0x00000002u, 0x0004002Bu, 0x00000009u, 0x00000012u,
    0x00000000u, 0x00040020u, 0x00000013u, 0x00000001u, 0x00000009u, 0x0004003Bu,
    0x00000013u, 0x00000014u, 0x00000001u, 0x00040020u, 0x00000016u, 0x00000002u,
    0x0000000Du, 0x00040020u, 0x0000001Au, 0x00000007u, 0x00000007u, 0x0004002Bu,
    0x00000009u, 0x0000001Du, 0x00000001u, 0x0004002Bu, 0x00000009u, 0x00000020u,
    0x00000002u, 0x00040020u, 0x00000021u, 0x00000007u, 0x00000008u, 0x0004002Bu,
    0x00000009u, 0x00000024u, 0x00000003u, 0x0004002Bu, 0x00000009u, 0x00000027u,
    0x00000004u, 0x00040020u, 0x00000028u, 0x00000007u, 0x00000009u, 0x0004002Bu,
    0x00000009u, 0x0000002Bu, 0x00000005u, 0x00040017u, 0x0000002Du, 0x00000006u,
    0x00000003u, 0x00040020u, 0x0000002Eu, 0x00000007u, 0x0000002Du, 0x00040020u,
    0x00000030u, 0x00000001u, 0x0000002Du, 0x0004003Bu, 0x00000030u, 0x00000031u,
    0x00000001u, 0x0004002Bu, 0x00000008u, 0x00000033u, 0x00000003u, 0x00040020u,
    0x00000034u, 0x00000007u, 0x00000006u, 0x0004002Bu, 0x00000008u, 0x0000003Cu,
    0x00000001u, 0x0004001Cu, 0x0000003Du, 0x00000006u, 0x0000003Cu, 0x0006001Eu,
    0x0000003Eu, 0x00000007u, 0x00000006u, 0x0000003Du, 0x0000003Du, 0x00040020u,
    0x0000003Fu, 0x00000003u, 0x0000003Eu, 0x0004003Bu, 0x0000003Fu, 0x00000040u,
    0x00000003u, 0x0004002Bu, 0x00000006u, 0x00000042u, 0x3F800000u, 0x00040020u,
    0x00000047u, 0x00000003u, 0x00000007u, 0x0004003Bu, 0x00000047u, 0x00000049u,
    0x00000003u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u,
    0x000200F8u, 0x00000005u, 0x0004003Bu, 0x0000000Bu, 0x0000000Cu, 0x00000007u,
    0x0004003Bu, 0x0000002Eu, 0x0000002Fu, 0x00000007u, 0x0004003Du, 0x00000009u,
    0x00000015u, 0x00000014u, 0x00060041u, 0x00000016u, 0x00000017u, 0x00000011u,
    0x00000012u, 0x00000015u, 0x0004003Du, 0x0000000Du, 0x00000018u, 0x00000017u,
    0x00050051u, 0x00000007u, 0x00000019u, 0x00000018u, 0x00000000u, 0x00050041u,
    0x0000001Au, 0x0000001Bu, 0x0000000Cu, 0x00000012u, 0x0003003Eu, 0x0000001Bu,
    0x00000019u, 0x00050051u, 0x00000007u, 0x0000001Cu, 0x00000018u, 0x00000001u,
    0x00050041u, 0x0000001Au, 0x0000001Eu, 0x0000000Cu, 0x0000001Du, 0x0003003Eu,
    0x0000001Eu, 0x0000001Cu, 0x00050051u, 0x00000008u, 0x0000001Fu, 0x00000018u,
    0x00000002u, 0x00050041u, 0x00000021u, 0x00000022u, 0x0000000Cu, 0x00000020u,
    0x0003003Eu, 0x00000022u, 0x0000001Fu, 0x00050051u, 0x00000008u, 0x00000023u,
    0x00000018u, 0x00000003u, 0x00050041u, 0x00000021u, 0x00000025u, 0x0000000Cu,
    0x00000024u, 0x0003003Eu, 0x00000025u, 0x00000023u, 0x00050051u, 0x00000009u,
    0x00000026u, 0x00000018u, 0x00000004u, 0x00050041u, 0x00000028u, 0x00000029u,
    0x0000000Cu, 0x00000027u, 0x0003003Eu, 0x00000029u, 0x00000026u, 0x00050051u,
    0x00000008u, 0x0000002Au, 0x00000018u, 0x00000005u, 0x00050041u, 0x00000021u,
    0x0000002Cu, 0x0000000Cu, 0x0000002Bu, 0x0003003Eu, 0x0000002Cu, 0x0000002Au,
    0x0004003Du, 0x0000002Du, 0x00000032u, 0x00000031u, 0x00060041u, 0x00000034u,
    0x00000035u, 0x0000000Cu, 0x00000012u, 0x00000033u, 0x0004003Du, 0x00000006u,
    0x00000036u, 0x00000035u, 0x0005008Eu, 0x0000002Du, 0x00000037u, 0x00000032u,
    0x00000036u, 0x00050041u, 0x0000001Au, 0x00000038u, 0x0000000Cu, 0x00000012u,
    0x0004003Du, 0x00000007u, 0x00000039u, 0x00000038u, 0x0008004Fu, 0x0000002Du,
    0x0000003Au, 0x00000039u, 0x00000039u, 0x00000000u, 0x00000001u, 0x00000002u,
    0x00050081u, 0x0000002Du, 0x0000003Bu, 0x00000037u, 0x0000003Au, 0x0003003Eu,
    0x0000002Fu, 0x0000003Bu, 0x0004003Du, 0x0000002Du, 0x00000041u, 0x0000002Fu,
    0x00050051u, 0x00000006u, 0x00000043u, 0x00000041u, 0x00000000u, 0x00050051u,
    0x00000006u, 0x00000044u, 0x00000041u, 0x00000001u, 0x00050051u, 0x00000006u,
    0x00000045u, 0x00000041u, 0x00000002u, 0x00070050u, 0x00000007u, 0x00000046u,
    0x00000043u, 0x00000044u, 0x00000045u, 0x00000042u, 0x00050041u, 0x00000047u,
    0x00000048u, 0x00000040u, 0x00000012u, 0x0003003Eu, 0x00000048u, 0x00000046u,
    0x00050041u, 0x0000001Au, 0x0000004Au, 0x0000000Cu, 0x0000001Du, 0x0004003Du,
    0x00000007u, 0x0000004Bu, 0x0000004Au, 0x0003003Eu, 0x00000049u, 0x0000004Bu,
    0x000100FDu, 0x00010038u,
};

// 经 glslangValidator + spirv-val 验证的 SPIR-V 1.0 实例片元着色器
static constexpr uint32_t kInstFragSpv[] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x0000000Du, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0006000Bu, 0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu,
    0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u, 0x0007000Fu, 0x00000004u,
    0x00000004u, 0x6E69616Du, 0x00000000u, 0x00000009u, 0x0000000Bu, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00040047u, 0x00000009u, 0x0000001Eu, 0x00000000u,
    0x00040047u, 0x0000000Bu, 0x0000001Eu, 0x00000000u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u,
    0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u,
    0x00000003u, 0x00000007u, 0x0004003Bu, 0x00000008u, 0x00000009u, 0x00000003u,
    0x00040020u, 0x0000000Au, 0x00000001u, 0x00000007u, 0x0004003Bu, 0x0000000Au,
    0x0000000Bu, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200F8u, 0x00000005u, 0x0004003Du, 0x00000007u, 0x0000000Cu,
    0x0000000Bu, 0x0003003Eu, 0x00000009u, 0x0000000Cu, 0x000100FDu, 0x00010038u,
};

}  // namespace

IndirectDrawDispatcher::~IndirectDrawDispatcher() { Shutdown(); }

bool IndirectDrawDispatcher::TestSphereFrustumCpu(const GpuInstanceInput& inst,
                                                  const FrustumPlanes& frustum) noexcept {
    const float cx = inst.centerAndRadius[0];
    const float cy = inst.centerAndRadius[1];
    const float cz = inst.centerAndRadius[2];
    const float radius = inst.centerAndRadius[3];
    for (int i = 0; i < 6; ++i) {
        const float* p = frustum.planes[i];
        const float dist = p[0] * cx + p[1] * cy + p[2] * cz + p[3];
        if (dist < -radius) {
            return false;
        }
    }
    return true;
}

rhi::Result IndirectDrawDispatcher::Initialize(rhi::Device& device, rhi::Format colorTargetFormat,
                                               bool forceCpuFallback) {
    Shutdown();
    device_ = &device;

    rhi::Result r = rhi::CreateDescriptorCache(device, descriptorCache_);
    if (!r.ok()) return r;

    const rhi::Caps& caps = device.GetCaps();
    gpuDrivenActive_ = !forceCpuFallback && caps.computeShader && caps.indirectDraw;
    multiDrawIndirectCountActive_ = gpuDrivenActive_ && caps.multiDrawIndirectCount;

    // 1. 创建实例绘制图形管线（GPU-Driven 与 CPU 回退共用完全一致的着色器与输入布局）
    std::span<const std::byte> vsBytes(reinterpret_cast<const std::byte*>(kInstVertSpv),
                                       sizeof(kInstVertSpv));
    rhi::ShaderDesc vsDesc{rhi::ShaderStage::Vertex, caps.shaderLanguage, vsBytes, "main",
                           "GpuDrivenInstVS"};
    r = device.CreateShader(vsDesc, instVs_);
    if (!r.ok()) return r;

    std::span<const std::byte> fsBytes(reinterpret_cast<const std::byte*>(kInstFragSpv),
                                       sizeof(kInstFragSpv));
    rhi::ShaderDesc fsDesc{rhi::ShaderStage::Fragment, caps.shaderLanguage, fsBytes, "main",
                           "GpuDrivenInstFS"};
    r = device.CreateShader(fsDesc, instFs_);
    if (!r.ok()) return r;

    std::array<rhi::BindingLayoutItem, 1> gfxItems{{
        {0, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Vertex, false, {}},
    }};
    r = device.CreateBindingLayout({gfxItems, "GpuDrivenGfxBL"}, gfxBindingLayout_);
    if (!r.ok()) return r;

    std::array<rhi::Handle<rhi::BindingLayout>, 1> gfxSetLayouts{gfxBindingLayout_};
    r = device.CreatePipelineLayout({gfxSetLayouts, 0, "GpuDrivenGfxPL"}, gfxPipelineLayout_);
    if (!r.ok()) return r;

    std::array<rhi::Format, 1> rtFormats{colorTargetFormat};
    std::array<rhi::VertexBinding, 1> vBindings{{{0, 12, false, 1}}};
    std::array<rhi::VertexAttribute, 1> vAttribs{{{0, 0, rhi::Format::RGB32Float, 0}}};

    rhi::PipelineDesc gpDesc{};
    gpDesc.type = rhi::PipelineType::Graphics;
    gpDesc.vertexShader = instVs_;
    gpDesc.fragmentShader = instFs_;
    gpDesc.layout = gfxPipelineLayout_;
    gpDesc.vertexInput = {vBindings, vAttribs};
    gpDesc.rasterizer.cullMode = rhi::CullMode::None;
    gpDesc.renderTargetFormats = rtFormats;
    gpDesc.debugName = "GpuDrivenGraphicsPSO";
    r = device.CreatePipeline(gpDesc, gfxPipeline_);
    if (!r.ok()) return r;

    // 2. 若硬件支持 Compute + IndirectDraw 且未强制回退，创建 Compute 剔除管线与两阶段 Hi-Z 剔除管线
    if (gpuDrivenActive_) {
        std::span<const std::byte> csBytes(reinterpret_cast<const std::byte*>(kCullCompSpv),
                                           sizeof(kCullCompSpv));
        rhi::ShaderDesc csDesc{rhi::ShaderStage::Compute, caps.shaderLanguage, csBytes, "main",
                               "GpuDrivenCullCS"};
        r = device.CreateShader(csDesc, cullCs_);
        if (!r.ok()) return r;

        std::array<rhi::BindingLayoutItem, 4> cullItems{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
            {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({cullItems, "GpuDrivenCullBL"}, cullBindingLayout_);
        if (!r.ok()) return r;

        std::array<rhi::Handle<rhi::BindingLayout>, 1> cullSetLayouts{cullBindingLayout_};
        r = device.CreatePipelineLayout({cullSetLayouts, 0, "GpuDrivenCullPL"},
                                        cullPipelineLayout_);
        if (!r.ok()) return r;

        rhi::PipelineDesc cpDesc{};
        cpDesc.type = rhi::PipelineType::Compute;
        cpDesc.computeShader = cullCs_;
        cpDesc.layout = cullPipelineLayout_;
        cpDesc.debugName = "GpuDrivenCullPSO";
        r = device.CreatePipeline(cpDesc, cullPipeline_);
        if (!r.ok()) return r;

        rhi::BufferDesc ubDesc{};
        ubDesc.size = 256;
        ubDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
        ubDesc.memory = rhi::MemoryType::GpuOnly;
        ubDesc.debugName = "GpuDrivenCullUBO";
        r = device.CreateBuffer(ubDesc, cullUniformBuffer_);
        if (!r.ok()) return r;

        rhi::BufferDesc cntDesc{};
        cntDesc.size = 16;
        cntDesc.usage =
            rhi::BufferUsage::Storage | rhi::BufferUsage::CopyDst | rhi::BufferUsage::CopySrc;
        cntDesc.memory = rhi::MemoryType::GpuOnly;
        cntDesc.debugName = "GpuDrivenInternalCountBuf";
        r = device.CreateBuffer(cntDesc, internalCountBuffer_);
        if (!r.ok()) return r;

        // 2.2 两阶段 Frustum + Hi-Z Compute 剔除管线（输出紧凑 DrawIndexedIndirectCount 参数与 GPU 统计）
        r = device.CreateShader(
            {rhi::ShaderStage::Compute, caps.shaderLanguage,
             compiled_shaders::SpvBytes(compiled_shaders::kGpuCullHiZCompSpv), "main",
             "GpuCullHiZCS"},
            hizCullCs_);
        if (!r.ok()) return r;

        std::array<rhi::BindingLayoutItem, 8> hizItems{{
            {0, rhi::BindingType::UniformBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {1, rhi::BindingType::ReadOnlyStorageBuffer, 1, rhi::ShaderStageFlags::Compute, false,
             {}},
            {2, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {3, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {4, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {5, rhi::BindingType::StorageBuffer, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {6, rhi::BindingType::SampledTexture, 1, rhi::ShaderStageFlags::Compute, false, {}},
            {7, rhi::BindingType::Sampler, 1, rhi::ShaderStageFlags::Compute, false, {}},
        }};
        r = device.CreateBindingLayout({hizItems, "GpuCullHiZBL"}, hizCullBL_);
        if (!r.ok()) return r;

        std::array<rhi::Handle<rhi::BindingLayout>, 1> hizLayouts{hizCullBL_};
        r = device.CreatePipelineLayout({hizLayouts, 0, "GpuCullHiZPL"}, hizCullPL_);
        if (!r.ok()) return r;

        rhi::PipelineDesc hizPd{};
        hizPd.type = rhi::PipelineType::Compute;
        hizPd.computeShader = hizCullCs_;
        hizPd.layout = hizCullPL_;
        hizPd.debugName = "GpuCullHiZPSO";
        r = device.CreatePipeline(hizPd, hizCullPipeline_);
        if (!r.ok()) return r;
    }

    initialized_ = true;
    return rhi::Result::Success();
}

void IndirectDrawDispatcher::Shutdown() {
    if (!device_) return;
    if (descriptorCache_) {
        descriptorCache_->Shutdown();
        descriptorCache_.reset();
    }
    if (hizCullPipeline_.IsValid()) {
        (void)device_->Destroy(hizCullPipeline_);
        hizCullPipeline_ = {};
    }
    if (hizCullPL_.IsValid()) {
        (void)device_->Destroy(hizCullPL_);
        hizCullPL_ = {};
    }
    if (hizCullBL_.IsValid()) {
        (void)device_->Destroy(hizCullBL_);
        hizCullBL_ = {};
    }
    if (hizCullCs_.IsValid()) {
        (void)device_->Destroy(hizCullCs_);
        hizCullCs_ = {};
    }
    if (internalCountBuffer_.IsValid()) {
        (void)device_->Destroy(internalCountBuffer_);
        internalCountBuffer_ = {};
    }
    if (cullUniformBuffer_.IsValid()) {
        (void)device_->Destroy(cullUniformBuffer_);
        cullUniformBuffer_ = {};
    }
    if (cullPipeline_.IsValid()) {
        (void)device_->Destroy(cullPipeline_);
        cullPipeline_ = {};
    }
    if (cullPipelineLayout_.IsValid()) {
        (void)device_->Destroy(cullPipelineLayout_);
        cullPipelineLayout_ = {};
    }
    if (cullBindingLayout_.IsValid()) {
        (void)device_->Destroy(cullBindingLayout_);
        cullBindingLayout_ = {};
    }
    if (cullCs_.IsValid()) {
        (void)device_->Destroy(cullCs_);
        cullCs_ = {};
    }
    if (gfxPipeline_.IsValid()) {
        (void)device_->Destroy(gfxPipeline_);
        gfxPipeline_ = {};
    }
    if (gfxPipelineLayout_.IsValid()) {
        (void)device_->Destroy(gfxPipelineLayout_);
        gfxPipelineLayout_ = {};
    }
    if (gfxBindingLayout_.IsValid()) {
        (void)device_->Destroy(gfxBindingLayout_);
        gfxBindingLayout_ = {};
    }
    if (instFs_.IsValid()) {
        (void)device_->Destroy(instFs_);
        instFs_ = {};
    }
    if (instVs_.IsValid()) {
        (void)device_->Destroy(instVs_);
        instVs_ = {};
    }
    initialized_ = false;
    gpuDrivenActive_ = false;
    multiDrawIndirectCountActive_ = false;
    device_ = nullptr;
}

rhi::Result IndirectDrawDispatcher::RecordCullPass(rhi::CommandList& cmd,
                                                   const GpuCullDispatchDesc& desc,
                                                   const FrustumPlanes& frustum,
                                                   bool emitExplicitBarrier) {
    if (!initialized_ || !device_) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState,
                                    "IndirectDrawDispatcher not initialized");
    }
    if (!gpuDrivenActive_) {
        // CPU 回退模式下无需 GPU Compute 剔除通道（C-12）
        return rhi::Result::Success();
    }
    if (!desc.instanceDataBuffer.IsValid() || !desc.drawArgsOutputBuffer.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "GpuCullDispatchDesc requires valid instance/output buffers");
    }
    if (desc.maxDrawCount == 0 || desc.maxDrawCount > device_->GetCaps().maxDrawIndirectCount) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "maxDrawCount is 0 or exceeds Caps.maxDrawIndirectCount");
    }

    rhi::BufferInfo outInfo = device_->GetBufferInfo(desc.drawArgsOutputBuffer);
    if (!rhi::Has(outInfo.usage, rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect)) {
        return rhi::Result::Failure(
            rhi::ErrorCode::ValidationFailed,
            "drawArgsOutputBuffer must declare both BufferUsage::Storage and BufferUsage::Indirect");
    }

    FrustumPlanes uploadData = frustum;
    uploadData.instanceCount = desc.maxDrawCount;
    std::span<const std::byte> uboBytes(reinterpret_cast<const std::byte*>(&uploadData),
                                        sizeof(uploadData));
    rhi::Result r = device_->GetUploadManager()->UploadBuffer(
        {cullUniformBuffer_, 0, sizeof(uploadData)}, uboBytes);
    if (!r.ok()) return r;

    r = device_->GetUploadManager()->Flush(cmd);
    if (!r.ok()) return r;

    rhi::Handle<rhi::Buffer> countBuf =
        desc.drawCountBuffer.IsValid() ? desc.drawCountBuffer : internalCountBuffer_;
    cmd.ClearBuffer(countBuf, 0, 4, 0);

    // 显式插入上传/清零后的通道内转换屏障，兼容 AutomaticBarrierMode::Disabled（如 RenderGraph 调度）
    std::array<rhi::BarrierDesc, 2> preDispatchBarriers{};
    preDispatchBarriers[0].buffer = cullUniformBuffer_;
    preDispatchBarriers[0].before = rhi::ResourceState::CopyDst;
    preDispatchBarriers[0].after = rhi::ResourceState::ConstantBuffer;
    preDispatchBarriers[1].buffer = countBuf;
    preDispatchBarriers[1].before = rhi::ResourceState::CopyDst;
    preDispatchBarriers[1].after = rhi::ResourceState::StorageReadWrite;
    cmd.ResourceBarriers(preDispatchBarriers);

    std::array<rhi::BindingItem, 4> items{};
    items[0].binding = 0;
    items[0].buffer = cullUniformBuffer_;
    items[1].binding = 1;
    items[1].buffer = desc.instanceDataBuffer;
    items[2].binding = 2;
    items[2].buffer = desc.drawArgsOutputBuffer;
    items[3].binding = 3;
    items[3].buffer = countBuf;

    rhi::Handle<rhi::BindingSet> cullSet{};
    rhi::BindingSetDesc bsDesc{cullBindingLayout_, items, "GpuDrivenCullSet"};
    r = descriptorCache_->AcquireOrUpdateSet(bsDesc, 0, cullSet);
    if (!r.ok()) return r;

    cmd.SetPipeline(cullPipeline_);
    cmd.SetBindingSet(0, cullSet);
    const uint32_t groupsX = (desc.maxDrawCount + 63u) / 64u;
    cmd.Dispatch(groupsX, 1, 1);

    if (emitExplicitBarrier) {
        rhi::BarrierDesc bd{};
        bd.buffer = desc.drawArgsOutputBuffer;
        bd.before = rhi::ResourceState::StorageWrite;
        bd.after = rhi::ResourceState::IndirectArgument;
        cmd.ResourceBarrier(bd);
    }
    return rhi::Result::Success();
}

rhi::Result IndirectDrawDispatcher::RecordHiZCullPass(rhi::CommandList& cmd,
                                                      rhi::DescriptorCache& descriptorCache,
                                                      const GpuHiZCullPassDesc& desc) const {
    if (!initialized_ || !device_) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState,
                                    "IndirectDrawDispatcher not initialized");
    }
    if (!gpuDrivenActive_ || !hizCullPipeline_.IsValid() || desc.dispatchItemCount == 0u) {
        return rhi::Result::Success();
    }
    if (!desc.cullUboBuffer.IsValid() || !desc.instanceDataBuffer.IsValid() ||
        !desc.drawArgsOutputBuffer.IsValid() || !desc.drawCountBuffer.IsValid() ||
        !desc.occludedListBuffer.IsValid() || !desc.statsBuffer.IsValid() ||
        !desc.hizTextureView.IsValid() || !desc.hizClampSampler.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "GpuHiZCullPassDesc missing required resource handles");
    }

    std::vector<rhi::BarrierDesc> preBarriers;
    if (desc.clearDrawCount) {
        cmd.ClearBuffer(desc.drawCountBuffer, 0, 4, 0u);
        rhi::BarrierDesc b{};
        b.buffer = desc.drawCountBuffer;
        b.before = rhi::ResourceState::CopyDst;
        b.after = rhi::ResourceState::StorageReadWrite;
        preBarriers.push_back(b);
    }
    if (desc.clearOccludedCount) {
        cmd.ClearBuffer(desc.occludedListBuffer, 0, 4, 0u);
        rhi::BarrierDesc b{};
        b.buffer = desc.occludedListBuffer;
        b.before = rhi::ResourceState::CopyDst;
        b.after = rhi::ResourceState::StorageReadWrite;
        preBarriers.push_back(b);
    }
    if (desc.clearStats) {
        cmd.ClearBuffer(desc.statsBuffer, 0, sizeof(GpuCullStats), 0u);
        rhi::BarrierDesc b{};
        b.buffer = desc.statsBuffer;
        b.before = rhi::ResourceState::CopyDst;
        b.after = rhi::ResourceState::StorageReadWrite;
        preBarriers.push_back(b);
    }
    if (!preBarriers.empty()) {
        cmd.ResourceBarriers(preBarriers);
    }

    std::array<rhi::BindingItem, 8> items{};
    items[0].binding = 0;
    items[0].buffer = desc.cullUboBuffer;
    items[1].binding = 1;
    items[1].buffer = desc.instanceDataBuffer;
    items[2].binding = 2;
    items[2].buffer = desc.drawArgsOutputBuffer;
    items[3].binding = 3;
    items[3].buffer = desc.drawCountBuffer;
    items[4].binding = 4;
    items[4].buffer = desc.occludedListBuffer;
    items[5].binding = 5;
    items[5].buffer = desc.statsBuffer;
    items[6].binding = 6;
    items[6].textureView = desc.hizTextureView;
    items[7].binding = 7;
    items[7].sampler = desc.hizClampSampler;

    rhi::Handle<rhi::BindingSet> set{};
    rhi::Result r = descriptorCache.AcquireStageSplitSet(
        {hizCullBL_, items, "GpuCullHiZSet"}, {rhi::ShaderStageFlags::Compute, 0, true}, set);
    if (!r.ok()) return r;

    cmd.SetPipeline(hizCullPipeline_);
    cmd.SetBindingSet(0, set);
    cmd.Dispatch((desc.dispatchItemCount + 63u) / 64u, 1u, 1u);
    return rhi::Result::Success();
}

rhi::Result IndirectDrawDispatcher::RecordDrawBatch(
    rhi::CommandList& cmd, rhi::Handle<rhi::Buffer> vertexBuffer,
    rhi::Handle<rhi::Buffer> indexBuffer, const GpuCullDispatchDesc& desc,
    std::span<const GpuInstanceInput> cpuInstancesForFallback, const FrustumPlanes& frustum,
    uint32_t* outCpuVisibleCount) {
    if (outCpuVisibleCount) *outCpuVisibleCount = 0;
    if (!initialized_ || !device_) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidState,
                                    "IndirectDrawDispatcher not initialized");
    }
    if (!vertexBuffer.IsValid() || !indexBuffer.IsValid() || !desc.instanceDataBuffer.IsValid()) {
        return rhi::Result::Failure(rhi::ErrorCode::InvalidArgument,
                                    "RecordDrawBatch requires valid vertex/index/instance buffers");
    }

    std::array<rhi::BindingItem, 1> items{};
    items[0].binding = 0;
    items[0].buffer = desc.instanceDataBuffer;

    rhi::Handle<rhi::BindingSet> gfxSet{};
    rhi::BindingSetDesc bsDesc{gfxBindingLayout_, items, "GpuDrivenGfxSet"};
    rhi::Result r = descriptorCache_->AcquireOrUpdateSet(bsDesc, 0, gfxSet);
    if (!r.ok()) return r;

    cmd.SetPipeline(gfxPipeline_);
    cmd.SetBindingSet(0, gfxSet);
    cmd.SetVertexBuffer(0, vertexBuffer, 0);
    cmd.SetIndexBuffer(indexBuffer, 0, rhi::IndexFormat::UInt32);

    if (gpuDrivenActive_) {
        if (multiDrawIndirectCountActive_ && desc.useMultiDrawIndirectCount &&
            desc.drawCountBuffer.IsValid()) {
            cmd.DrawIndexedIndirectCount(desc.drawArgsOutputBuffer, 0, desc.drawCountBuffer, 0,
                                         desc.maxDrawCount, sizeof(DrawIndexedIndirectCmd));
        } else {
            cmd.DrawIndexedIndirect(desc.drawArgsOutputBuffer, 0, desc.maxDrawCount,
                                    sizeof(DrawIndexedIndirectCmd));
        }
    } else {
        const size_t limit =
            std::min<size_t>(cpuInstancesForFallback.size(), desc.maxDrawCount);
        uint32_t visible = 0;
        for (size_t i = 0; i < limit; ++i) {
            const auto& inst = cpuInstancesForFallback[i];
            if (!TestSphereFrustumCpu(inst, frustum)) continue;
            cmd.DrawIndexed(inst.indexCount, 1, inst.firstIndex, inst.vertexOffset,
                            inst.firstInstance);
            ++visible;
        }
        if (outCpuVisibleCount) *outCpuVisibleCount = visible;
    }
    return rhi::Result::Success();
}

}  // namespace renderer::gpu_driven
