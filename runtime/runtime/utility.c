#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "psbridge.h"
#include "psbridge_log.h"

#define DIALOG_NONE 0
#define DIALOG_INIT 1
#define DIALOG_VISIBLE 2
#define DIALOG_QUIT 3
#define DIALOG_FINISHED 4

#define SAVEDATA_LOAD_NO_DATA 0x80110307
#define SAVEDATA_SIZES_NO_DATA 0x801103c7
#define SAVEDATA_SIZES_PARAM 0x801103c8
#define SAVEDATA_SIZES 8
#define SAVEDATA_CLUSTER_BYTES (32u * 1024)
#define SAVEDATA_FREE_KB (1024u * 1024)

typedef struct {
    u32 size;
    s32 language;
    s32 button_swap;
    s32 graphics_thread;
    s32 access_thread;
    s32 font_thread;
    s32 sound_thread;
    s32 result;
    s32 reserved[4];
} UtilityDialog;

typedef struct {
    s32 cluster_size;
    s32 free_clusters;
    s32 free_kb;
    char free_text[8];
} SavedataFreeInfo;

typedef struct {
    s32 used_clusters;
    s32 used_kb;
    char used_text[8];
    s32 used_32kb;
    char used_32kb_text[8];
} SavedataUsedInfo;

typedef struct {
    char game_name[16];
    char save_name[20];
    SavedataUsedInfo info;
} SavedataSlotInfo;

typedef struct {
    u32 buffer;
    u32 buffer_size;
    u32 size;
    s32 unknown;
} SavedataFileData;

typedef struct {
    UtilityDialog dialog;
    s32 mode;
    s32 bind;
    s32 overwrite;
    char game_name[16];
    char save_name[20];
    u32 save_name_list;
    char file_name[16];
    u32 data_buffer;
    u32 data_buffer_size;
    u32 data_size;
    u8 sfo[0x504];
    SavedataFileData images_and_sound[4];
    u32 new_data;
    s32 focus;
    s32 abort_status;
    u32 ms_free;
    u32 ms_data;
    u32 utility_data;
} SavedataParams;

_Static_assert(sizeof(SavedataParams) == 1500, "Invalid PSP savedata parameter layout");

typedef struct {
    UtilityDialog dialog;
    s32 unknown;
    s32 mode;
    u32 error;
    char message[512];
    u32 options;
    s32 button;
} MessageParams;

typedef struct {
    s32 unknown0;
    s32 unknown1;
    s32 language;
    s32 unknown2;
    s32 input_type;
    s32 lines;
    s32 unknown3;
    u32 description;
    u32 input;
    u32 output_length;
    u32 output;
    s32 result;
    u32 output_limit;
} OskData;

typedef struct {
    UtilityDialog dialog;
    s32 field_count;
    u32 fields;
    s32 state;
    s32 unknown;
} OskParams;

static int osk_status;

static int savedata_status;
static int message_status;

static u32 osk_params_address;

static OskParams *osk_params(void)
{
    return psbridge_game_pointer((void *)(uintptr_t)osk_params_address);
}

static int osk_init(void *address)
{
    OskParams *params = psbridge_game_pointer(address);

    if (!params || params->field_count < 1 || params->field_count > 8 || !params->fields)
        return -1;

    if (!psbridge_game_pointer((void *)(uintptr_t)params->fields))
        return -1;

    params->dialog.result = 0;
    params->state = 1;
    osk_params_address = (u32)(uintptr_t)address;
    osk_status = DIALOG_INIT;

    PRINT_LOG("osk gozou inicio parametros %08lx campos %ld dados %08lx\n",
        (unsigned long)osk_params_address,
        (long)params->field_count,
        (unsigned long)params->fields);
    return 0;
}

static int osk_update(void)
{
    OskParams *params = osk_params();
    OskData *fields;
    int index;

    if (!params || osk_status != DIALOG_VISIBLE)
        return 0;

    fields = psbridge_game_pointer((void *)(uintptr_t)params->fields);

    if(!fields)
        return -1;

    for (index = 0; index < params->field_count; index++) {
        static const u16 fallback[] = {'g', 'o', 'z', 'e', 'i'};
        u16 *input = psbridge_game_pointer((void *) (uintptr_t)fields[index].input);
        u16 *output = psbridge_game_pointer((void *) (uintptr_t)fields[index].output);
        u32 capacity = fields[index].output_length;
        u32 limit;
        u32 length = 0;

        if (!output || !capacity)
            return -1;

        limit = capacity - 1;
        if (fields[index].output_limit && fields[index].output_limit < limit)
            limit = fields[index].output_limit;

        if (input) {
            while (length < limit && input[length]) {
                output[length] = input[length];
                length++;
            }
        }

        if (!length) {
            u32 fallback_length = sizeof(fallback) / sizeof(fallback[0]);

            while (length < limit && length < fallback_length) {
                output[length] = fallback[length];
                length++;
            }

            fields[index].result = 2;
        } else {
            fields[index].result = 0;
        }

        output[length] = 0;
    }

    params->state = 4;
    osk_status = DIALOG_QUIT;
    return 0;
}

static int osk_get_status(void)
{
    OskParams *params = osk_params();
    int current = osk_status;

    if (osk_status == DIALOG_INIT) {
        osk_status = DIALOG_VISIBLE;

        if (params)
            params->state = 3;
        } else if (osk_status == DIALOG_FINISHED) {
            osk_status = DIALOG_NONE;
            osk_params_address = 0;

            if (params)
                params->state = 0;
        }

    return current;
}

static int osk_shutdown(void)
{
    OskParams *params = osk_params();

    if (params)
        params->state = 5;
    osk_status = DIALOG_FINISHED;

    PRINT_LOG("osk terminou de gozar e liberou pra nós\n");
    return 0;
}

static int next_status(int *status)
{
    int current = *status;

    if (current == DIALOG_INIT)
        *status = DIALOG_VISIBLE;
    else if (current == DIALOG_FINISHED)
        *status = DIALOG_NONE;

    return current;
}

static u32 savedata_clusters(u64 bytes)
{
    return (bytes + SAVEDATA_CLUSTER_BYTES - 1) / SAVEDATA_CLUSTER_BYTES;
}

static void savedata_size_text(char text[8], u32 kb, int round_up)
{
    static const char *const units[] = {"KB", "MB", "GB"};
    unsigned int unit = 0;

    while (kb >= 1024 && unit < 2) {
        kb = (kb + (round_up ? 1023 : 0)) / 1024;
        ++unit;
    }

    memset(text, 0, 8);
    snprintf(text, 8, "%u %s", (unsigned int)kb, units[unit]);
}

static u32 savedata_sizes(const SavedataParams *params)
{
    SavedataFreeInfo *free_info = psbridge_guest_buffer(params->ms_free, sizeof(*free_info));
    SavedataSlotInfo *slot = psbridge_guest_buffer(params->ms_data, sizeof(*slot));
    SavedataUsedInfo *required = psbridge_guest_buffer(params->utility_data, sizeof(*required));

    if (free_info) {
        free_info->cluster_size = SAVEDATA_CLUSTER_BYTES;
        free_info->free_clusters = SAVEDATA_FREE_KB / (SAVEDATA_CLUSTER_BYTES / 1024);
        free_info->free_kb = SAVEDATA_FREE_KB;
        savedata_size_text(free_info->free_text, SAVEDATA_FREE_KB, 0);
    }

    if (required) {
        u32 clusters = 2;

        if (params->file_name[0])
            clusters += savedata_clusters((u64)params->data_size + 16);

        for (int i = 0; i < 4; ++i)
            clusters += savedata_clusters(params->images_and_sound[i].size);

        required->used_clusters = clusters;
        required->used_kb = clusters * (SAVEDATA_CLUSTER_BYTES / 1024);
        required->used_32kb = required->used_kb;
        savedata_size_text(required->used_text, required->used_kb, 1);
        memcpy(required->used_32kb_text, required->used_text, sizeof(required->used_text));
    }

    if (slot) {
        memset(&slot->info, 0, sizeof(slot->info));
        return SAVEDATA_SIZES_NO_DATA;
    }

    return 0;
}

static int savedata_init(void *address)
{
    u32 guest_address = (u32)(uintptr_t)address;
    SavedataParams *params = psbridge_guest_buffer(guest_address, sizeof(UtilityDialog) + sizeof(s32));

    if (!params)
        return -1;

    params->dialog.result = 0;

    if (params->mode == SAVEDATA_SIZES) {
        if (params->dialog.size < sizeof(*params) || !psbridge_guest_buffer(guest_address, sizeof(*params)))
            params->dialog.result = SAVEDATA_SIZES_PARAM;
        else
            params->dialog.result = savedata_sizes(params);
    } else if (
        params->mode == 0 ||
        params->mode == 2 ||
        params->mode == 4 ||
        params->mode == 15 ||
        params->mode == 16
    )
        params->dialog.result = SAVEDATA_LOAD_NO_DATA;

    savedata_status = DIALOG_INIT;
    return 0;
}

static int message_init(void *address)
{
    MessageParams *params = psbridge_game_pointer(address);

    if (!params)
        return -1;

    params->dialog.result = 0;
    params->button = 1;
    message_status = DIALOG_INIT;
    return 0;
}

extern inline __attribute__((always_inline)) int psbridge_utility(u32 nid, void *argument)
{
    if (nid == 0x50c4cd57)
        return savedata_init(argument);

    if (nid == 0x4b85c861)
        return osk_update();

    if (nid == 0xf6269b82)
        return osk_init(argument);

    if (nid == 0xf3f76017)
        return osk_get_status();

    if (nid == 0x3dfaeba9)
        return osk_shutdown();

    if (nid == 0xd4b95ffb) {
        if (savedata_status == DIALOG_VISIBLE)
            savedata_status = DIALOG_QUIT;
        return 0;
    }

    if (nid == 0x9790b33c) {
        savedata_status = DIALOG_FINISHED;
        return 0;
    }

    if (nid == 0x8874dbe0)
        return next_status(&savedata_status);

    if (nid == 0x2ad8e239)
        return message_init(argument);

    if (nid == 0x95fc253b) {
        if (message_status == DIALOG_VISIBLE)
            message_status = DIALOG_QUIT;
        return 0;
    }

    if (nid == 0x67af3428) {
        message_status = DIALOG_FINISHED;
        return 0;
    }

    if (nid == 0x9a1c91d7)
        return next_status(&message_status);

    if (nid == 0x4928bd96) {
        message_status = DIALOG_QUIT;
        return 0;
    }

    return 0;
}
