/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "sysdeps.h"
#include "dialog.h"
#include "dlgDsp.h"
#include "parameters.h"

#ifndef DSP_EMULATION
# define DSP_EMULATION 0
#endif

namespace {
enum DspObjects {
    DSP_BOX, DSP_TITLE, DSP_ENABLE,
    DSP_TEXT1, DSP_TEXT2, DSP_TEXT3, DSP_TEXT4, DSP_TEXT5,
    DSP_STATUS, DSP_APPLY, DSP_CANCEL, DSP_SAVE_HELP
};
SGOBJ dsp_dialog[] = {
    {SGBOX, SG_BACKGROUND, 0, 0,0,76,25, nullptr,0},
    {SGTEXT, 0,0, 32,1,12,1, "DSP 56001",0},
    {SGCHECKBOX, SG_SELECTABLE,0, 3,3,40,1, "Emulate the Falcon DSP",0},
    {SGTEXT, 0,0, 3,6,70,1, "The emulated DSP runs in real time at 32 MHz once a program",0},
    {SGTEXT, 0,0, 3,7,70,1, "loads code into it, which keeps one host core busy.",0},
    {SGTEXT, 0,0, 3,9,70,1, "Switch it off if you don't use DSP software. The DSP is then",0},
    {SGTEXT, 0,0, 3,10,70,1, "absent, as on a machine without one, and EmuTOS reports no DSP.",0},
    {SGTEXT, 0,0, 3,12,70,1, "A change takes effect at the next reboot.",0},
    {SGTEXT, 0,0, 3,15,70,1, "",0},
    {SGBUTTON, SG_SELECTABLE|SG_EXIT|SG_DEFAULT,0, 45,20,12,1, "Apply",0},
    {SGBUTTON, SG_SELECTABLE|SG_EXIT|SG_CANCEL,0, 60,20,12,1, "Cancel",0},
    {SGTEXT, 0,0, 3,23,70,1, "After Apply, use Save in the main setup to keep this setting.",0},
    {-1,0,0,0,0,0,0,nullptr,0}
};

class DlgDsp: public Dialog {
public:
    DlgDsp():Dialog(dsp_dialog)
    {
        dlg[DSP_ENABLE].state=bx_options.dsp.enabled ? SG_SELECTED : 0;
        if (!DSP_EMULATION) {
            dlg[DSP_ENABLE].state|=SG_DISABLED;
            dlg[DSP_STATUS].txt="This ARAnyM was built without DSP emulation.";
        } else
            dlg[DSP_STATUS].txt="";
    }
    int processDialog() override
    {
        switch (return_obj) {
        case DSP_CANCEL:
            return GUI_CLOSE;
        case DSP_APPLY:
            if (DSP_EMULATION)
                bx_options.dsp.enabled=(dlg[DSP_ENABLE].state&SG_SELECTED)!=0;
            return GUI_CLOSE;
        }
        return_obj=-1;
        return GUI_CONTINUE;
    }
};
}

Dialog *DlgDspOpen(void)
{
    return new DlgDsp;
}
