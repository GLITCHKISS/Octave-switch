// The Nintendo Switch's input (homebrew: libnx's pad and touch screen). Player 1's controller -- handheld Joy-Con, a
// Pro Controller or a pair -- as gamepad 0, its buttons onto Octave's: A B X Y, L R as L1 R1, ZL ZR as L2 R2, + and -
// as Start and Select, the stick clicks; and ZR as the GameCube's Z too (a GameCube game's Z on its right shoulder,
// where ZR is). Sticks to -1..1, the triggers (digital here) 0 or 1. The touch screen, handheld, as touch 0.
#if PLATFORM_SWITCH

#include "Input/Input.h"
#include "Input/InputUtils.h"

#include "Engine.h"
#include "Log.h"
#include "Maths.h"
#include "System/System.h"

#include "System/Switch/SwitchInclude.h"

static PadState sPad;

void INP_Initialize()
{
    InputInit();

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&sPad);
    hidInitializeTouchScreen();
}

void INP_Shutdown()
{
    InputShutdown();
}

void INP_Update()
{
    InputAdvanceFrame();
    InputState& input = GetEngineState()->mInput;

    padUpdate(&sPad);
    const uint64_t down = padGetButtons(&sPad);
    GamepadState& pad = input.mGamepads[0];

    pad.mConnected = padIsConnected(&sPad);

    pad.mButtons[GAMEPAD_A] = (down & HidNpadButton_A) != 0;
    pad.mButtons[GAMEPAD_B] = (down & HidNpadButton_B) != 0;
    pad.mButtons[GAMEPAD_X] = (down & HidNpadButton_X) != 0;
    pad.mButtons[GAMEPAD_Y] = (down & HidNpadButton_Y) != 0;
    pad.mButtons[GAMEPAD_Z] = (down & HidNpadButton_ZR) != 0;
    pad.mButtons[GAMEPAD_L1] = (down & HidNpadButton_L) != 0;
    pad.mButtons[GAMEPAD_R1] = (down & HidNpadButton_R) != 0;
    pad.mButtons[GAMEPAD_L2] = (down & HidNpadButton_ZL) != 0;
    pad.mButtons[GAMEPAD_R2] = (down & HidNpadButton_ZR) != 0;
    pad.mButtons[GAMEPAD_THUMBL] = (down & HidNpadButton_StickL) != 0;
    pad.mButtons[GAMEPAD_THUMBR] = (down & HidNpadButton_StickR) != 0;
    pad.mButtons[GAMEPAD_START] = (down & HidNpadButton_Plus) != 0;
    pad.mButtons[GAMEPAD_SELECT] = (down & HidNpadButton_Minus) != 0;
    pad.mButtons[GAMEPAD_LEFT] = (down & HidNpadButton_Left) != 0;
    pad.mButtons[GAMEPAD_RIGHT] = (down & HidNpadButton_Right) != 0;
    pad.mButtons[GAMEPAD_UP] = (down & HidNpadButton_Up) != 0;
    pad.mButtons[GAMEPAD_DOWN] = (down & HidNpadButton_Down) != 0;

    const HidAnalogStickState left = padGetStickPos(&sPad, 0);
    const HidAnalogStickState right = padGetStickPos(&sPad, 1);
    const float scale = 1.0f / float(JOYSTICK_MAX);
    pad.mAxes[GAMEPAD_AXIS_LTHUMB_X] = glm::clamp(left.x * scale, -1.0f, 1.0f);
    pad.mAxes[GAMEPAD_AXIS_LTHUMB_Y] = glm::clamp(left.y * scale, -1.0f, 1.0f);
    pad.mAxes[GAMEPAD_AXIS_RTHUMB_X] = glm::clamp(right.x * scale, -1.0f, 1.0f);
    pad.mAxes[GAMEPAD_AXIS_RTHUMB_Y] = glm::clamp(right.y * scale, -1.0f, 1.0f);
    pad.mAxes[GAMEPAD_AXIS_LTRIGGER] = (down & HidNpadButton_ZL) ? 1.0f : 0.0f;
    pad.mAxes[GAMEPAD_AXIS_RTRIGGER] = (down & HidNpadButton_ZR) ? 1.0f : 0.0f;

    HidTouchScreenState touch = {};
    if (hidGetTouchScreenStates(&touch, 1) > 0 && touch.count > 0)
    {
        INP_SetTouch(0);
        INP_SetTouchPosition(int32_t(touch.touches[0].x), int32_t(touch.touches[0].y), 0);
    }
    else
    {
        INP_ClearTouch(0);
    }

    InputPostUpdate();
}

void INP_SetCursorPos(int32_t x, int32_t y)
{
}

void INP_ShowCursor(bool show)
{
}

void INP_LockCursor(bool lock)
{
}

void INP_TrapCursor(bool trap)
{
}

const char* INP_ShowSoftKeyboard(bool show)
{
    if (show)
    {
        static char sTextBuffer[256] = {};
        SwkbdConfig kbd;
        if (R_SUCCEEDED(swkbdCreate(&kbd, 0)))
        {
            swkbdConfigMakePresetDefault(&kbd);
            const Result rc = swkbdShow(&kbd, sTextBuffer, sizeof(sTextBuffer));
            swkbdClose(&kbd);
            if (R_SUCCEEDED(rc))
            {
                return sTextBuffer;
            }
        }
    }
    return nullptr;
}

bool INP_IsSoftKeyboardShown()
{
    return false;
}

void INP_SetGamepadRumble(float low, float high, float seconds, int32_t gamepadIndex)
{
    // (not yet: libnx's HD rumble wants its devices set up per controller style)
}

#endif
