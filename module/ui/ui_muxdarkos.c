#include "ui_muxshare.h"
#include "ui_muxdarkos.h"

#define DARKOS(NAME, UDATA)                                                                                            \
    lv_obj_t *ui_pnl_##NAME##_darkos;                                                                                  \
    lv_obj_t *ui_lbl_##NAME##_darkos;                                                                                  \
    lv_obj_t *ui_ico_##NAME##_darkos;                                                                                  \
    lv_obj_t *ui_dro_##NAME##_darkos;

DARKOS_ELEMENTS
#undef DARKOS

void init_muxdarkos(lv_obj_t *ui_pnl_content) {
#define DARKOS(NAME, UDATA) CREATE_OPTION_ITEM(darkos, NAME);
    DARKOS_ELEMENTS
#undef DARKOS
}