#pragma once

/*
 * The registers of the RV770 that are used, by the names that AMD gives them in "Radeon R6xx/R7xx
 * 3D Register Reference Guide" and in its driver for Linux. All are 32 bits wide.
 */

/* --- Accessible by the processor ------------------------------------------- */

#define INDEX 0x0000 /* a register that is not among the first 64 KiB */
#define DATA  0x0004 /* and its value */

#define SRBM_STATUS     0x0E50
#define SRBM_SOFT_RESET 0x0E60
#define RESET_GRBM      (1u << 8)

/* How the card translates addresses, which it only does outside of its own memory. */
#define VM_L2_CNTL                                0x1400
#define ENABLE_L2_CACHE                           (1u << 0)
#define ENABLE_L2_FRAGMENT_PROCESSING             (1u << 1)
#define ENABLE_L2_PTE_CACHE_LRU_UPDATE_BY_WRITE   (1u << 9)
#define EFFECTIVE_L2_QUEUE_SIZE(size)             ((size) << 14)
#define VM_L2_CNTL2                               0x1404
#define VM_L2_CNTL3                               0x1408
#define CACHE_UPDATE_MODE(mode)                   ((mode) << 6)
#define VM_CONTEXT0_CNTL                          0x1410 /* the first of seven */
#define VM_CONTEXTS                               7
#define ENABLE_CONTEXT                            (1u << 0)
#define RANGE_PROTECTION_FAULT_ENABLE_DEFAULT     (1u << 4)
#define VM_CONTEXT0_REQUEST_RESPONSE              0x1470
#define REQUEST_INVALIDATE                        1
#define RESPONSE(value)                           ((value) >> 4 & 0xF)
#define RESPONSE_FAILED                           2
#define VM_CONTEXT0_INVALIDATION_LOW_ADDR         0x1490
#define VM_CONTEXT0_INVALIDATION_HIGH_ADDR        0x14B0
#define VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR 0x1518
#define VM_CONTEXT0_PAGE_TABLE_BASE_ADDR          0x153C
#define VM_CONTEXT0_PAGE_TABLE_START_ADDR         0x155C
#define VM_CONTEXT0_PAGE_TABLE_END_ADDR           0x157C

/* The memory of the card. */
#define MC_VM_FB_LOCATION                 0x2024
#define MC_VM_AGP_TOP                     0x2028
#define MC_VM_AGP_BOT                     0x202C
#define MC_VM_AGP_BASE                    0x2030
#define MC_VM_SYSTEM_APERTURE_LOW_ADDR    0x2034
#define MC_VM_SYSTEM_APERTURE_HIGH_ADDR   0x2038
#define MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR 0x203C
#define MC_VM_MB_L1_TLB0_CNTL             0x2234 /* the first of four */
#define MC_VM_MD_L1_TLB0_CNTL             0x2654 /* the first of three */
#define ENABLE_L1_TLB                     (1u << 0)
#define ENABLE_L1_FRAGMENT_PROCESSING     (1u << 1)
#define SYSTEM_ACCESS_MODE_NOT_IN_SYS     (3u << 3)
#define EFFECTIVE_L1_TLB_SIZE(size)       ((size) << 15)
#define EFFECTIVE_L1_QUEUE_SIZE(size)     ((size) << 18)
#define MC_ARB_RAMCFG                     0x2760
#define RAMCFG_ROWS(value)                ((value) >> 3 & 7)
#define RAMCFG_BURST_LENGTH(value)        ((value) >> 9 & 1)
#define CONFIG_MEMSIZE                    0x5428

/* How the processor gets to it. */
#define HDP_HOST_PATH_CNTL  0x2C00
#define HDP_NONSURFACE_BASE 0x2C04
#define HDP_NONSURFACE_INFO 0x2C08
#define HDP_NONSURFACE_SIZE 0x2C0C
#define HDP_SURFACES        0x2C14 /* five registers for each of 32, at a distance of 0x18 bytes */
#define HDP_DEBUG1          0x2F34
#define HDP_TILING_CONFIG   0x2F3C

#define DMA_TILING_CONFIG         0x3EC8
#define CGTS_SYS_TCC_DISABLE      0x3F90
#define CGTS_USER_SYS_TCC_DISABLE 0x3F94
#define DCP_TILING_CONFIG         0x6CA0

#define GRBM_CNTL             0x8000
#define GRBM_READ_TIMEOUT(time) ((time) << 0)
#define GRBM_STATUS           0x8010
#define GRBM_STATUS2          0x8014
#define GRBM_SOFT_RESET       0x8020
#define RESET_CP              (1u << 0)
#define RESET_CB              (1u << 1)
#define RESET_DB              (1u << 3)
#define RESET_PA              (1u << 5)
#define RESET_SC              (1u << 6)
#define RESET_SPI             (1u << 8)
#define RESET_SH              (1u << 9)
#define RESET_SX              (1u << 10)
#define RESET_TC              (1u << 11)
#define RESET_TA              (1u << 12)
#define RESET_VC              (1u << 13)
#define RESET_VGT             (1u << 14)

/* The processor for commands. */
#define SCRATCH_REG0        0x8500
#define SCRATCH_UMSK        0x8540
#define CP_SEM_WAIT_TIMER   0x85BC
#define CP_STALLED_STAT1    0x8674
#define CP_STALLED_STAT2    0x8678
#define CP_BUSY_STAT        0x867C
#define CP_STAT             0x8680
#define CP_ME_CNTL          0x86D8
#define CP_PFP_HALT         (1u << 26)
#define CP_ME_HALT          (1u << 28)
#define CP_RB_RPTR          0x8700
#define CP_RB_WPTR_DELAY    0x8704
#define CP_QUEUE_THRESHOLDS 0x8760
#define ROQ_IB1_START(start) ((start) << 0)
#define ROQ_IB2_START(start) ((start) << 8)
#define CP_MEQ_THRESHOLDS   0x8764
#define CP_PERFMON_CNTL     0x87FC
#define CP_RB_BASE          0xC100
#define CP_RB_CNTL          0xC104
#define RB_BUFSZ(size)      ((size) << 0)
#define RB_BLKSZ(size)      ((size) << 8)
#define RB_NO_UPDATE        (1u << 27)
#define RB_RPTR_WR_ENA      (1u << 31)
#define CP_RB_RPTR_WR       0xC108
#define CP_RB_WPTR          0xC114
#define CP_PFP_UCODE_ADDR   0xC150
#define CP_PFP_UCODE_DATA   0xC154
#define CP_ME_RAM_RADDR     0xC158
#define CP_ME_RAM_WADDR     0xC15C
#define CP_ME_RAM_DATA      0xC160
#define CP_DEBUG            0xC1FC
#define DMA_TILING_CONFIG2  0xD0B8

/* Everything that draws. */
#define VGT_CACHE_INVALIDATION     0x88C4
#define VC_AND_TC                  2
#define AUTO_INVLD_EN(what)        ((what) << 6)
#define ES_AND_GS_AUTO             3
#define VGT_GS_PER_ES              0x88C8
#define VGT_ES_PER_GS              0x88CC
#define VGT_GS_VERTEX_REUSE        0x88D4
#define VGT_GS_PER_VS              0x88E8
#define CC_GC_SHADER_PIPE_CONFIG   0x8950
#define INACTIVE_PIPES(value)      ((value) >> 8 & 0xFF)
#define VGT_NUM_INSTANCES          0x8974
#define PA_CL_ENHANCE              0x8A14
#define CLIP_VTX_REORDER_ENA       (1u << 0)
#define NUM_CLIP_SEQ(count)        ((count) << 1)
#define PA_SC_LINE_STIPPLE_STATE   0x8B10
#define PA_SC_MULTI_CHIP_CNTL      0x8B20
#define PA_SC_FORCE_EOV_MAX_CNTS   0x8B24
#define PA_SC_FIFO_SIZE            0x8BCC
#define SQ_CONFIG                  0x8C00
#define VC_ENABLE                  (1u << 0)
#define DX9_CONSTS                 (1u << 2)
#define ALU_INST_PREFER_VECTOR     (1u << 3)
#define VS_PRIO(priority)          ((priority) << 26)
#define GS_PRIO(priority)          ((priority) << 28)
#define ES_PRIO(priority)          ((priority) << 30)
#define SQ_GPR_RESOURCE_MGMT_1     0x8C04
#define SQ_GPR_RESOURCE_MGMT_2     0x8C08
#define SQ_THREAD_RESOURCE_MGMT    0x8C0C
#define SQ_STACK_RESOURCE_MGMT_1   0x8C10
#define SQ_STACK_RESOURCE_MGMT_2   0x8C14
#define SQ_MS_FIFO_SIZES           0x8CF0
#define SQ_DYN_GPR_CNTL_PS_FLUSH_REQ 0x8D8C
#define SQ_DYN_GPR_SIZE_SIMD_AB_0  0x8DB0 /* the first of eight */
#define SX_EXPORT_BUFFER_SIZES     0x900C
#define SX_DEBUG_1                 0x9058
#define ENABLE_NEW_SMX_ADDRESS     (1u << 16)
#define SPI_CONFIG_CNTL            0x9100
#define DISABLE_INTERP_1           (1u << 5)
#define SPI_CONFIG_CNTL_1          0x913C
#define VTX_DONE_DELAY(delay)      ((delay) << 0)
#define CGTS_TCC_DISABLE           0x9148
#define CGTS_USER_TCC_DISABLE      0x914C
#define TA_CNTL_AUX                0x9508
#define DISABLE_CUBE_ANISO         (1u << 1)
#define SYNC_GRADIENT              (1u << 24)
#define SYNC_WALKER                (1u << 25)
#define SYNC_ALIGNER               (1u << 26)
#define TCP_CNTL                   0x9610
#define VC_ENHANCE                 0x9714
#define DB_DEBUG                   0x9830
#define DB_WATERMARKS              0x9838
#define DB_DEBUG3                  0x98B0
#define DB_CLK_OFF_DELAY(delay)    ((delay) << 11)
#define GB_TILING_CONFIG           0x98F0
#define PIPE_TILING(pipes)         ((pipes) << 1)
#define BANK_TILING(banks)         ((banks) << 4)
#define GROUP_SIZE(size)           ((size) << 6)
#define ROW_TILING(rows)           ((rows) << 8)
#define BANK_SWAPS(size)           ((size) << 11)
#define SAMPLE_SPLIT(split)        ((split) << 14)
#define BACKEND_MAP(map)           ((map) << 16)
#define CC_RB_BACKEND_DISABLE      0x98F4
#define DISABLED_BACKENDS(value)   ((value) >> 16 & 0xFF)
#define SMX_DC_CTL0                0xA020
#define CACHE_DEPTH(depth)         ((depth) << 1)
#define SMX_EVENT_CTL              0xA02C
#define ES_FLUSH_CTL(value)        ((value) << 0)
#define GS_FLUSH_CTL(value)        ((value) << 3)
#define ACK_FLUSH_CTL(value)       ((value) << 6)
#define SYNC_FLUSH_CTL             (1u << 8)

/* --- Set by commands ------------------------------------------------------- */

#define WAIT_UNTIL         0x8040
#define WAIT_CP_DMA_IDLE   (1u << 8)
#define WAIT_3D_IDLE       (1u << 15)
#define WAIT_3D_IDLECLEAN  (1u << 17)
#define VGT_PRIMITIVE_TYPE 0x8958
#define TRIANGLE_LIST      4

/* The depths. Sizes are counted in tiles of 8 x 8 pixels, minus 1, and addresses in 256 bytes. */
#define DB_DEPTH_SIZE           0x28000
#define PITCH_TILE_MAX(tiles)   ((tiles) << 0)
#define SLICE_TILE_MAX(tiles)   ((tiles) << 10)
#define DB_DEPTH_VIEW           0x28004
#define DB_DEPTH_BASE           0x2800C
#define DB_DEPTH_INFO           0x28010
#define DEPTH_X8_24             (2u << 0)
#define DEPTH_ARRAY_MODE(mode)  ((mode) << 15)
#define DB_STENCIL_CLEAR        0x28028
#define DB_DEPTH_CONTROL        0x28800
#define Z_ENABLE                (1u << 1)
#define Z_WRITE_ENABLE          (1u << 2)
#define ZFUNC(function)         ((function) << 4)
#define DB_SHADER_CONTROL       0x2880C
#define LATE_Z                  (0u << 4)
#define EARLY_Z_THEN_LATE_Z     (1u << 4)
#define DUAL_EXPORT_ENABLE      (1u << 9)
#define DB_RENDER_CONTROL       0x28D0C
#define ZPASS_INCREMENT_DISABLE (1u << 11)
#define DB_RENDER_OVERRIDE      0x28D10
#define DISABLE_HIERARCHY       (2u << 0 | 2u << 2 | 2u << 4)
#define DB_HTILE_SURFACE        0x28D24
#define DB_SRESULTS_COMPARE_STATE0 0x28D28
#define DB_PREFETCH_LIMIT       0x28D34
#define DB_ALPHA_TO_MASK        0x28D44

/* The colours. */
#define CB_COLOR0_BASE          0x28040
#define CB_COLOR0_SIZE          0x28060
#define CB_COLOR0_VIEW          0x28080
#define CB_COLOR0_INFO          0x280A0 /* the first of eight */
#define COLOR_FORMAT(format)    ((format) << 2)
#define COLOR_ARRAY_MODE(mode)  ((mode) << 8)
#define COMP_SWAP_ALT           (1u << 16)
#define BLEND_CLAMP             (1u << 20)
#define SIMPLE_FLOAT            (1u << 24)
#define EXPORT_NORM             (1u << 27)
#define CB_COLOR0_TILE          0x280C0
#define CB_COLOR0_FRAG          0x280E0
#define CB_COLOR0_MASK          0x28100
#define CB_TARGET_MASK          0x28238
#define CB_SHADER_MASK          0x2823C
#define CB_BLEND0_CONTROL       0x28780
#define CB_SHADER_CONTROL       0x287A0
#define CB_BLEND_CONTROL        0x28804
#define COLOR_SRCBLEND(factor)  ((factor) << 0)
#define COLOR_DESTBLEND(factor) ((factor) << 8)
#define CB_COLOR_CONTROL        0x28808
#define SPECIAL_DISABLE         (1u << 4)
#define PER_MRT_BLEND           (1u << 7)
#define TARGET_BLEND_ENABLE     (1u << 8)
#define ROP3_COPY               (0xCCu << 16)
#define CB_CLRCMP_CONTROL       0x28C30

/* From triangles to pixels. */
#define PA_SC_SCREEN_SCISSOR_TL   0x28030
#define PA_SC_WINDOW_OFFSET       0x28200
#define PA_SC_WINDOW_SCISSOR_TL   0x28204
#define PA_SC_CLIPRECT_RULE       0x2820C
#define PA_SC_EDGERULE            0x28230
#define PA_SC_GENERIC_SCISSOR_TL  0x28240
#define PA_SC_VPORT_SCISSOR_0_TL  0x28250
#define WINDOW_OFFSET_DISABLE     (1u << 31)
#define PA_SC_VPORT_ZMIN_0        0x282D0
#define PA_CL_VPORT_XSCALE_0      0x2843C
#define PA_CL_CLIP_CNTL           0x28810
#define DX_LINEAR_ATTR_CLIP_ENA   (1u << 24)
#define PA_SU_SC_MODE_CNTL        0x28814
#define FRONT_AS_TRIANGLES        (2u << 5)
#define BACK_AS_TRIANGLES         (2u << 8)
#define POLY_OFFSET_FRONT_ENABLE  (1u << 11)
#define POLY_OFFSET_BACK_ENABLE   (1u << 12)
#define PROVOKING_VTX_LAST        (1u << 19)
#define PA_CL_VTE_CNTL            0x28818
#define VPORT_SCALE_OFFSET_ENA    (0x3Fu << 0)
#define VTX_W0_FMT                (1u << 10)
#define PA_CL_VS_OUT_CNTL         0x2881C
#define PA_CL_NANINF_CNTL         0x28820
#define PA_SU_POINT_SIZE          0x28A00
#define PA_SC_LINE_STIPPLE        0x28A0C
#define PA_SC_MPASS_PS_CNTL       0x28A48
#define PA_SC_MODE_CNTL           0x28A4C
#define FORCE_EOV_CNTDWN_ENABLE   (1u << 14)
#define FORCE_EOV_REZ_ENABLE      (1u << 16)
#define ZMM_LINE_OFFSET           (1u << 20)
#define VPORT_SCISSOR_ENABLE      (1u << 22)
#define PA_SC_LINE_CNTL           0x28C00
#define PA_SC_AA_CONFIG           0x28C04
#define PA_SU_VTX_CNTL            0x28C08
#define PIX_CENTER_HALF           (1u << 0)
#define ROUND_TO_EVEN             (2u << 1)
#define QUANT_MODE_256TH          (5u << 3)
#define PA_CL_GB_VERT_CLIP_ADJ    0x28C0C
#define PA_SC_AA_SAMPLE_LOCS_MCTX 0x28C1C
#define PA_SC_AA_MASK             0x28C48
#define PA_SU_POLY_OFFSET_DB_FMT_CNTL 0x28DF8
#define DEPTH_HAS_24_BITS         (-24 & 0xFF)
#define PA_SU_POLY_OFFSET_CLAMP   0x28DFC
#define PA_SU_POLY_OFFSET_FRONT_SCALE 0x28E00

/* What programs export. */
#define SX_MISC               0x28350
#define SX_SURFACE_SYNC       0x28354
#define SX_ALPHA_TEST_CONTROL 0x28410
#define ALPHA_FUNC(function)  ((function) << 0)
#define ALPHA_TEST_ENABLE     (1u << 3)
#define SX_ALPHA_REF          0x28438

/* What becomes of the vertices. */
#define VGT_MAX_VTX_INDX            0x28400
#define VGT_INDX_OFFSET             0x28408
#define VGT_OUTPUT_PATH_CNTL        0x28A10
#define VGT_ENHANCE                 0x28A50
#define VGT_PRIMITIVEID_EN          0x28A84
#define VGT_MULTI_PRIM_IB_RESET_EN  0x28A94
#define VGT_INSTANCE_STEP_RATE_0    0x28AA0
#define VGT_STRMOUT_EN              0x28AB0
#define VGT_STRMOUT_BUFFER_EN       0x28B20
#define VGT_VERTEX_REUSE_BLOCK_CNTL 0x28C58
#define VGT_OUT_DEALLOC_CNTL        0x28C5C

/* What programs get. */
#define SPI_VS_OUT_ID_0         0x28614
#define SPI_PS_INPUT_CNTL_0     0x28644
#define SEMANTIC(number)        ((number) << 0)
#define DEFAULT_ONE             (3u << 8)
#define SPI_VS_OUT_CONFIG       0x286C4
#define VS_EXPORT_COUNT(count)  ((count) << 1)
#define SPI_THREAD_GROUPING     0x286C8
#define SPI_PS_IN_CONTROL_0     0x286CC
#define NUM_INTERP(count)       ((count) << 0)
#define PERSP_GRADIENT_ENA      (1u << 28)
#define SPI_INTERP_CONTROL_0    0x286D4
#define SPI_INPUT_Z             0x286D8
#define SPI_FOG_CNTL            0x286DC

/* The programs. */
#define SQ_PGM_START_PS         0x28840
#define SQ_PGM_RESOURCES_PS     0x28850
#define NUM_GPRS(count)         ((count) << 0)
#define DX10_CLAMP              (1u << 21)
#define SQ_PGM_EXPORTS_PS       0x28854
#define EXPORT_COLORS(count)    ((count) << 1)
#define SQ_PGM_START_VS         0x28858
#define SQ_PGM_RESOURCES_VS     0x28868
#define SQ_PGM_START_FS         0x28894
#define SQ_PGM_RESOURCES_FS     0x288A4
#define SQ_ESGS_RING_ITEMSIZE   0x288A8
#define SQ_PGM_CF_OFFSET_PS     0x288CC
#define SQ_VTX_SEMANTIC_CLEAR   0x288E0
#define SQ_ALU_CONST_BUFFER_SIZE_PS_0 0x28140
#define SQ_ALU_CONST_BUFFER_SIZE_VS_0 0x28180

/* What programs can access: constants, textures and vertices, and how to read textures. */
#define SQ_ALU_CONSTANT_PS      0x30000
#define SQ_TEX_RESOURCE_PS      0x38000
#define SQ_VTX_RESOURCE_VS      (0x38000 + 160 * 7 * 4)
#define SQ_TEX_SAMPLER_PS       0x3C000
#define SQ_VTX_BASE_VTX_LOC     0x3CFF0

/* The words of a texture. */
#define TEX_DIM_2D              (1u << 0)
#define TEX_ARRAY_MODE(mode)    ((mode) << 3)
#define TEX_PITCH(tiles)        ((tiles) << 8)
#define TEX_WIDTH(width)        ((width) << 19)
#define TEX_HEIGHT(height)      ((height) << 0)
#define TEX_FORMAT(format)      ((format) << 26)
#define TEX_REQUEST_SIZE(size)  ((size) << 14)
#define TEX_SELECT(x, y, z, w)  ((x) << 16 | (y) << 19 | (z) << 22 | (w) << 25)
#define TEX_LAST_LEVEL(level)   ((level) << 0)
#define TEX_MAX_ANISO(ratio)    ((ratio) << 2)
#define TEX_VALID               (2u << 30)

/* The words of a sampler. */
#define CLAMP_X(mode)           ((mode) << 0)
#define CLAMP_Y(mode)           ((mode) << 3)
#define TEX_WRAP                0
#define TEX_CLAMP_LAST_TEXEL    2
#define XY_MAG_FILTER(filter)   ((filter) << 9)
#define XY_MIN_FILTER(filter)   ((filter) << 12)
#define MIP_FILTER(filter)      ((filter) << 17)
#define MAX_LOD(level)          ((level) << 6 << 10) /* with 6 bits for fractions */
#define SAMPLER_NORMAL          (1u << 31)

/* The words of vertices. */
#define VTX_BASE_ADDRESS_HI(address) ((address) << 0)
#define VTX_STRIDE(size)        ((size) << 8)
#define VTX_VALID               (3u << 30)

/* How pixels are arranged in memory: row by row, or in tiles. */
#define ARRAY_LINEAR_ALIGNED  1u
#define ARRAY_1D_TILED_THIN1  2u

#define FORMAT_8_8_8_8 0x1Au

/* --- Commands -------------------------------------------------------------- */

#define PACKET2 0x80000000u /* does nothing, and has no further words */

#define PACKET_CONTEXT_CONTROL  0x28
#define PACKET_INDEX_TYPE       0x2A
#define PACKET_DRAW_INDEX_AUTO  0x2D
#define PACKET_NUM_INSTANCES    0x2F
#define PACKET_CP_DMA           0x41
#define CP_SYNC                 (1u << 31)
#define PACKET_SURFACE_SYNC     0x43
#define FULL_CACHE_ENA          (1u << 20)
#define TC_ACTION_ENA           (1u << 23)
#define VC_ACTION_ENA           (1u << 24)
#define SH_ACTION_ENA           (1u << 27)
#define PACKET_ME_INITIALIZE    0x44
#define PACKET_EVENT_WRITE      0x46
#define PACKET_EVENT_WRITE_EOP  0x47
#define EVENT_TYPE(type)        ((type) << 0)
#define EVENT_INDEX(index)      ((index) << 8)
#define CACHE_FLUSH_AND_INV_TS  0x14
#define CACHE_FLUSH_AND_INV     0x16
#define FLUSH_AND_INV_DB_META   0x2C
#define FLUSH_AND_INV_CB_META   0x2E
#define DATA_SEL_32_BITS        (1u << 29)
#define PACKET_SET_CONFIG_REG   0x68
#define PACKET_SET_CONTEXT_REG  0x69
#define PACKET_SET_ALU_CONST    0x6A
#define PACKET_SET_RESOURCE     0x6D
#define PACKET_SET_SAMPLER      0x6E
#define PACKET_SET_CTL_CONST    0x6F
#define DRAW_AUTO_INDEX         2
