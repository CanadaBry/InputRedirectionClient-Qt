// InputRedirectionClient-Qt — Qt6 + SDL3 port.
//
// Gamepad input is read through SDL3 instead of Qt5's QtGamepad module (which
// was discontinued and has no Qt6 release). The GUI, settings, button
// remapping, virtual touch screen and UDP framing are unchanged from the
// original; only the gamepad backend is swapped.
//
// The logical button ids below intentionally mirror the old
// QGamepadManager::GamepadButton values, so existing QSettings (button
// remaps, touch button positions, IP address, ...) keep working as-is.

#ifdef _MSC_VER
#define _USE_MATH_DEFINES
#endif

#include <QWidget>
#include <QApplication>
#include <QDebug>
#include <QtEndian>
#include <QUdpSocket>
#include <QTimer>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QCheckBox>
#include <QDialog>
#include <QMouseEvent>
#include <QCloseEvent>
#include <QSettings>
#include <QComboBox>
#include <QPainter>
#include <QSocketNotifier>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QListWidget>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#define CPAD_BOUND          0x5d0
#define CPP_BOUND           0x7f

#define TOUCH_SCREEN_WIDTH  320
#define TOUCH_SCREEN_HEIGHT 240

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;

// Logical gamepad buttons. Values are identical to QGamepadManager::GamepadButton
// from Qt5's QtGamepad module so that saved settings remain compatible.
enum GamepadButton {
    ButtonInvalid = -1,
    ButtonA = 0,
    ButtonB,
    ButtonX,
    ButtonY,
    ButtonL1,
    ButtonR1,
    ButtonL2,
    ButtonR2,
    ButtonSelect,
    ButtonStart,
    ButtonL3,
    ButtonR3,
    ButtonUp,
    ButtonDown,
    ButtonRight,
    ButtonLeft,
    ButtonCenter,
    ButtonGuide
};

double lx = 0.0, ly = 0.0;
double rx = 0.0, ry = 0.0;
u32 buttons = 0;
u32 interfaceButtons = 0;
// Enabled 3DS targets that frames are fanned out to; rebuilt from the
// target list UI whenever it changes.
QList<QHostAddress> targetAddresses;
int yAxisMultiplier = 1;
bool abInverse = false;
bool xyInverse = false;

bool touchScreenPressed;
QPoint touchScreenPosition;

QSettings settings("TuxSH", "InputRedirectionClient-Qt");

GamepadButton variantToButton(QVariant variant)
{
    return static_cast<GamepadButton>(variant.toInt());
}

// Read a gamepad button setting, falling back to `fallback` when unset.
// Stored as plain ints so the values stay compatible with the Qt5 version.
GamepadButton readButton(const QString &key, GamepadButton fallback)
{
    return variantToButton(settings.value(key, static_cast<int>(fallback)));
}

GamepadButton homeButton = readButton("ButtonHome", ButtonInvalid);
GamepadButton powerButton = readButton("ButtonPower", ButtonInvalid);
GamepadButton powerLongButton = readButton("ButtonPowerLong", ButtonInvalid);

GamepadButton touchButton1 = readButton("ButtonT1", ButtonInvalid);
GamepadButton touchButton2 = readButton("ButtonT2", ButtonInvalid);
int touchButton1X = settings.value("touchButton1X", 0).toInt(),
    touchButton1Y = settings.value("touchButton1Y", 0).toInt(),
    touchButton2X = settings.value("touchButton2X", 0).toInt(),
    touchButton2Y = settings.value("touchButton2Y", 0).toInt();

GamepadButton hidButtonsAB[] = {
    readButton("ButtonA", ButtonA),
    readButton("ButtonB", ButtonB),
};

GamepadButton hidButtonsMiddle[] = {
    readButton("ButtonSelect", ButtonSelect),
    readButton("ButtonStart", ButtonStart),
    readButton("ButtonRight", ButtonRight),
    readButton("ButtonLeft", ButtonLeft),
    readButton("ButtonUp", ButtonUp),
    readButton("ButtonDown", ButtonDown),
    readButton("ButtonR", ButtonR1),
    readButton("ButtonL", ButtonL1),
};

GamepadButton hidButtonsXY[] = {
    readButton("ButtonX", ButtonX),
    readButton("ButtonY", ButtonY),
};

GamepadButton irButtons[] = {
    readButton("ButtonZR", ButtonR2),
    readButton("ButtonZL", ButtonL2),
};

/*GamepadButton speButtons[] = {
    ButtonL3,
    ButtonR3,
    ButtonGuide,
};*/

// True if the given logical button is currently held down.
// Guards against ButtonInvalid so a "None" remap never shifts by -1 (UB).
static inline bool isPressed(GamepadButton button)
{
    return button != ButtonInvalid && (buttons & (1u << button)) != 0;
}

void sendFrame(void)
{
    u32 hidPad = 0xfff;
    if(!abInverse)
    {
        for(u32 i = 0; i < 2; i++)
        {
            if(isPressed(hidButtonsAB[i]))
                hidPad &= ~(1u << i);
        }
    }
    else
    {
        for(u32 i = 0; i < 2; i++)
        {
            if(isPressed(hidButtonsAB[1-i]))
                hidPad &= ~(1u << i);
        }
    }

    for(u32 i = 2; i < 10; i++)
    {
        if(isPressed(hidButtonsMiddle[i-2]))
            hidPad &= ~(1u << i);
    }

    if(!xyInverse)
    {
        for(u32 i = 10; i < 12; i++)
        {
            if(isPressed(hidButtonsXY[i-10]))
                hidPad &= ~(1u << i);
        }
    }
    else
    {
        for(u32 i = 10; i < 12; i++)
        {
            if(isPressed(hidButtonsXY[1-(i-10)]))
                hidPad &= ~(1u << i);
        }
    }

    u32 irButtonsState = 0;
    for(u32 i = 0; i < 2; i++)
    {
            if(isPressed(irButtons[i]))
                irButtonsState |= 1u << (i + 1);
    }

    /*u32 specialButtonsState = 0;
    for(u32 i = 0; i < 3; i++)
    {

        if(buttons & (1 << speButtons[i]))
            specialButtonsState |= 1 << i;
    }
    specialButtonsState |= interfaceButtons;*/

    u32 touchScreenState = 0x2000000;
    u32 circlePadState = 0x7ff7ff;
    u32 cppState = 0x80800081;

    if(lx != 0.0 || ly != 0.0)
    {
        u32 x = (u32)(lx * CPAD_BOUND + 0x800);
        u32 y = (u32)(ly * CPAD_BOUND + 0x800);
        x = x >= 0xfff ? (lx < 0.0 ? 0x000 : 0xfff) : x;
        y = y >= 0xfff ? (ly < 0.0 ? 0x000 : 0xfff) : y;

        circlePadState = (y << 12) | x;
    }

    if(rx != 0.0 || ry != 0.0 || irButtonsState != 0)
    {
        // We have to rotate the c-stick position 45°. Thanks, Nintendo.
        u32 x = (u32)(M_SQRT1_2 * (rx + ry) * CPP_BOUND + 0x80);
        u32 y = (u32)(M_SQRT1_2 * (ry - rx) * CPP_BOUND + 0x80);
        x = x >= 0xff ? (rx < 0.0 ? 0x00 : 0xff) : x;
        y = y >= 0xff ? (ry < 0.0 ? 0x00 : 0xff) : y;

        cppState = (y << 24) | (x << 16) | (irButtonsState << 8) | 0x81;
    }

    if(touchScreenPressed)
    {
        u32 x = (u32)(0xfff * std::min(std::max(0, touchScreenPosition.x()), TOUCH_SCREEN_WIDTH)) / TOUCH_SCREEN_WIDTH;
        u32 y = (u32)(0xfff * std::min(std::max(0, touchScreenPosition.y()), TOUCH_SCREEN_HEIGHT)) / TOUCH_SCREEN_HEIGHT;
        touchScreenState = (1 << 24) | (y << 12) | x;
    }

    QByteArray ba(20, 0);
    qToLittleEndian(hidPad, (uchar *)ba.data());
    qToLittleEndian(touchScreenState, (uchar *)ba.data() + 4);
    qToLittleEndian(circlePadState, (uchar *)ba.data() + 8);
    qToLittleEndian(cppState, (uchar *)ba.data() + 12);
    qToLittleEndian(interfaceButtons, (uchar *)ba.data() + 16);

    // Fan out: the same frame is sent to every enabled target. Frames carry
    // absolute state, so each 3DS can reconstruct input independently and no
    // per-target coordination is needed. One socket is reused for all sends.
    static QUdpSocket udpSocket;
    for (const QHostAddress &target : targetAddresses)
        udpSocket.writeDatagram(ba, target, 4950);
}

// ---------------------------------------------------------------------------
// SDL3 gamepad backend (replaces the old QGamepadManager-based GamepadMonitor)
// ---------------------------------------------------------------------------

// Map an SDL3 gamepad button to the logical button id used by this app.
// SDL's SOUTH/EAST/WEST/NORTH are position-based (bottom/right/left/top),
// which matches the app's "A (bottom)", "B (right)", "X (left)", "Y (top)"
// labels and the QtGamepad evdev backend's BTN_* mapping.
static GamepadButton sdlButtonToLogical(SDL_GamepadButton button)
{
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH:          return ButtonA;
    case SDL_GAMEPAD_BUTTON_EAST:           return ButtonB;
    case SDL_GAMEPAD_BUTTON_WEST:           return ButtonX;
    case SDL_GAMEPAD_BUTTON_NORTH:          return ButtonY;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:  return ButtonL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ButtonR1;
    case SDL_GAMEPAD_BUTTON_BACK:           return ButtonSelect;
    case SDL_GAMEPAD_BUTTON_START:          return ButtonStart;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK:     return ButtonL3;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK:    return ButtonR3;
    case SDL_GAMEPAD_BUTTON_DPAD_UP:        return ButtonUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:      return ButtonDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:      return ButtonLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:     return ButtonRight;
    case SDL_GAMEPAD_BUTTON_GUIDE:          return ButtonGuide;
    default:                                return ButtonInvalid;
    }
}

// Normalize an SDL3 axis value (Sint16, -32768..32767) to [-1.0, 1.0].
// Identical to the normalization QtGamepad's own SDL2 backend applied, so
// stick values match the old Qt5 build bit for bit.
static double normalizeAxis(Sint16 value)
{
    return value >= 0 ? value / 32767.0 : value / 32768.0;
}

struct OpenGamepad {
    SDL_JoystickID instanceId;
    SDL_Gamepad *gamepad;
};

struct SdlGamepadMonitor : public QObject {
    bool sdlInitialized = false;
    std::vector<OpenGamepad> gamepads;
    QTimer *pollTimer = nullptr;

    SdlGamepadMonitor(QObject *parent = nullptr) : QObject(parent)
    {
        // SDL3's SDL_Init returns bool (true on success), unlike SDL2's int.
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            qWarning() << "SDL_Init(SDL_INIT_GAMEPAD) failed:" << SDL_GetError();
            return;
        }
        sdlInitialized = true;

        // Open gamepads that are already connected.
        int count = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&count);
        for (int i = 0; i < count; i++)
            openGamepad(ids[i]);
        SDL_free(ids);

        // Pump SDL's event queue from the Qt event loop. SDL_PollEvent()
        // pumps implicitly, so a short-interval timer is enough; the old
        // QtGamepad backend delivered events the same way (synchronously
        // into the Qt event loop).
        pollTimer = new QTimer(this);
        connect(pollTimer, &QTimer::timeout, this,
                [this](void)
        {
            pumpSdlEvents();
        });
        pollTimer->start(5);
    }

    virtual ~SdlGamepadMonitor(void)
    {
        for (OpenGamepad &entry : gamepads)
            SDL_CloseGamepad(entry.gamepad);
        gamepads.clear();
        if (sdlInitialized)
            SDL_Quit();
    }

    void openGamepad(SDL_JoystickID instanceId)
    {
        for (OpenGamepad &entry : gamepads) {
            if (entry.instanceId == instanceId)
                return; // already open
        }

        SDL_Gamepad *gamepad = SDL_OpenGamepad(instanceId);
        if (gamepad == nullptr) {
            qWarning() << "Failed to open gamepad:" << SDL_GetError();
            return;
        }
        gamepads.push_back({instanceId, gamepad});
        qDebug() << "Gamepad connected:" << SDL_GetGamepadName(gamepad);
    }

    void closeGamepad(SDL_JoystickID instanceId)
    {
        for (auto it = gamepads.begin(); it != gamepads.end(); ++it) {
            if (it->instanceId == instanceId) {
                SDL_CloseGamepad(it->gamepad);
                gamepads.erase(it);
                qDebug() << "Gamepad disconnected:" << instanceId;
                return;
            }
        }
    }

    // State updates only — the caller sends the frame (one datagram per
    // event, exactly like the old signal handlers did).
    void handleButtonPress(GamepadButton button)
    {
        buttons |= (1u << button);

        if (button == homeButton)
            interfaceButtons |= 1;
        if (button == powerButton)
            interfaceButtons |= 2;
        if (button == powerLongButton)
            interfaceButtons |= 4;

        if (button == touchButton1) {
            touchScreenPressed = true;
            touchScreenPosition = QPoint(touchButton1X, touchButton1Y);
        }
        if (button == touchButton2) {
            touchScreenPressed = true;
            touchScreenPosition = QPoint(touchButton2X, touchButton2Y);
        }
    }

    void handleButtonRelease(GamepadButton button)
    {
        buttons &= ~(1u << button);

        if (button == homeButton)
            interfaceButtons &= ~1u;
        if (button == powerButton)
            interfaceButtons &= ~2u;
        if (button == powerLongButton)
            interfaceButtons &= ~4u;

        if ((button == touchButton1) || (button == touchButton2))
            touchScreenPressed = false;
    }

    void pumpSdlEvents(void)
    {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_EVENT_GAMEPAD_ADDED:
                openGamepad(event.gdevice.which);
                break;

            case SDL_EVENT_GAMEPAD_REMOVED:
                closeGamepad(event.gdevice.which);
                break;

            case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
                GamepadButton button = sdlButtonToLogical(static_cast<SDL_GamepadButton>(event.gbutton.button));
                if (button != ButtonInvalid) {
                    handleButtonPress(button);
                    sendFrame();
                }
                break;
            }

            case SDL_EVENT_GAMEPAD_BUTTON_UP: {
                GamepadButton button = sdlButtonToLogical(static_cast<SDL_GamepadButton>(event.gbutton.button));
                if (button != ButtonInvalid) {
                    handleButtonRelease(button);
                    sendFrame();
                }
                break;
            }

            case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
                double value = normalizeAxis(event.gaxis.value);
                switch (event.gaxis.axis) {
                case SDL_GAMEPAD_AXIS_LEFTX:
                    lx = value;
                    break;
                case SDL_GAMEPAD_AXIS_LEFTY:
                    // Sign compensation kept from the original Qt5 version
                    // (SDL reports "up" as negative, same as evdev did).
                    ly = yAxisMultiplier * -value;
                    break;

                case SDL_GAMEPAD_AXIS_RIGHTX:
                    rx = value;
                    break;
                case SDL_GAMEPAD_AXIS_RIGHTY:
                    ry = yAxisMultiplier * -value;
                    break;

                case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
                    // SDL3 reports triggers as axes; this app (and both old
                    // QtGamepad backends) treat them as digital buttons.
                    if (event.gaxis.value != 0)
                        handleButtonPress(ButtonL2);
                    else
                        handleButtonRelease(ButtonL2);
                    break;
                case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
                    if (event.gaxis.value != 0)
                        handleButtonPress(ButtonR2);
                    else
                        handleButtonRelease(ButtonR2);
                    break;

                default: break;
                }
                sendFrame();
                break;
            }

            default: break;
            }
        }
    }
};

struct TouchScreen : public QDialog {
    TouchScreen(QWidget *parent = nullptr) : QDialog(parent)
    {
        this->setFixedSize(TOUCH_SCREEN_WIDTH, TOUCH_SCREEN_HEIGHT);
        this->setWindowFlags(Qt::CustomizeWindowHint | Qt::WindowTitleHint);
        this->setWindowTitle(tr("InputRedirectionClient-Qt - Touch screen"));
    }

    void mousePressEvent(QMouseEvent *ev)
    {
        if(ev->button() == Qt::LeftButton)
        {
            touchScreenPressed = true;
            touchScreenPosition = ev->pos();
            sendFrame();
        }
    }

    void mouseMoveEvent(QMouseEvent *ev)
    {
        if(touchScreenPressed && (ev->buttons() & Qt::LeftButton))
        {
            touchScreenPosition = ev->pos();
            sendFrame();
        }
    }

    void mouseReleaseEvent(QMouseEvent *ev)
    {
        if(ev->button() == Qt::LeftButton)
        {
            touchScreenPressed = false;
            sendFrame();
        }
    }

    void closeEvent(QCloseEvent *ev)
    {
        touchScreenPressed = false;
        sendFrame();
        ev->accept();
    }

    void paintEvent(QPaintEvent *)
    {
        QPainter painter(this);

        if (settings.value("ButtonT1", static_cast<int>(ButtonInvalid)).toInt() != ButtonInvalid)
        {
            QPen pen(QColor("#f00"));
            painter.setPen(pen);
            painter.drawEllipse(QPoint(settings.value("touchButton1X", 0).toInt(), settings.value("touchButton1Y", 0).toInt()), 3, 3);
        }
        if (settings.value("ButtonT2", static_cast<int>(ButtonInvalid)).toInt() != ButtonInvalid)
        {
            QPen pen(QColor("#00f"));
            painter.setPen(pen);
            painter.drawEllipse(QPoint(settings.value("touchButton2X", 0).toInt(), settings.value("touchButton2Y", 0).toInt()), 3, 3);
        }
    }
};

struct FrameTimer : public QTimer {
    FrameTimer(QObject *parent = nullptr) : QTimer(parent)
    {
        connect(this, &QTimer::timeout, this,
                [](void)
        {
            sendFrame();
        });
    }
};

struct RemapConfig : public QDialog {
private:
    QVBoxLayout *layout;
    QFormLayout *formLayout;
    QComboBox *comboBoxA, *comboBoxB, *comboBoxX, *comboBoxY, *comboBoxL, *comboBoxR,
        *comboBoxUp, *comboBoxDown, *comboBoxLeft, *comboBoxRight, *comboBoxStart, *comboBoxSelect,
        *comboBoxZL, *comboBoxZR, *comboBoxHome, *comboBoxPower, *comboBoxPowerLong, *comboBoxTouch1, *comboBoxTouch2;
    QLineEdit *touchButton1XEdit, *touchButton1YEdit,
        *touchButton2XEdit, *touchButton2YEdit;
    QPushButton *saveButton, *closeButton;

    QComboBox* populateItems(GamepadButton button)
    {
        QComboBox *comboBox = new QComboBox();
        comboBox->addItem("A (bottom)", static_cast<int>(ButtonA));
        comboBox->addItem("B (right)", static_cast<int>(ButtonB));
        comboBox->addItem("X (left)", static_cast<int>(ButtonX));
        comboBox->addItem("Y (top)", static_cast<int>(ButtonY));
        comboBox->addItem("Right", static_cast<int>(ButtonRight));
        comboBox->addItem("Left", static_cast<int>(ButtonLeft));
        comboBox->addItem("Up", static_cast<int>(ButtonUp));
        comboBox->addItem("Down", static_cast<int>(ButtonDown));
        comboBox->addItem("RB", static_cast<int>(ButtonR1));
        comboBox->addItem("LB", static_cast<int>(ButtonL1));
        comboBox->addItem("Select", static_cast<int>(ButtonSelect));
        comboBox->addItem("Start", static_cast<int>(ButtonStart));
        comboBox->addItem("RT", static_cast<int>(ButtonR2));
        comboBox->addItem("LT", static_cast<int>(ButtonL2));
        comboBox->addItem("L3", static_cast<int>(ButtonL3));
        comboBox->addItem("R3", static_cast<int>(ButtonR3));
        comboBox->addItem("Guide", static_cast<int>(ButtonGuide));
        comboBox->addItem("None", static_cast<int>(ButtonInvalid));

        int index = comboBox->findData(static_cast<int>(button));
        comboBox->setCurrentIndex(index);

        return comboBox;
    }

    QVariant currentData(QComboBox *comboBox)
    {
        QVariant variant;

        variant = comboBox->itemData(comboBox->currentIndex());

        return variant;
    }

public:
    RemapConfig(QWidget *parent = nullptr, QDialog *ts = nullptr) : QDialog(parent)
    {
        this->setFixedSize(TOUCH_SCREEN_WIDTH, 700);
        this->setWindowFlags(Qt::CustomizeWindowHint | Qt::WindowTitleHint);
        this->setWindowTitle(tr("InputRedirectionClient-Qt - Button Config"));

        layout = new QVBoxLayout(this);

        comboBoxA = populateItems(readButton("ButtonA", ButtonA));
        comboBoxB = populateItems(readButton("ButtonB", ButtonB));
        comboBoxX = populateItems(readButton("ButtonX", ButtonX));
        comboBoxY = populateItems(readButton("ButtonY", ButtonY));
        comboBoxUp = populateItems(readButton("ButtonUp", ButtonUp));
        comboBoxDown = populateItems(readButton("ButtonDown", ButtonDown));
        comboBoxLeft = populateItems(readButton("ButtonLeft", ButtonLeft));
        comboBoxRight = populateItems(readButton("ButtonRight", ButtonRight));
        comboBoxL = populateItems(readButton("ButtonL", ButtonL1));
        comboBoxR = populateItems(readButton("ButtonR", ButtonR1));
        comboBoxSelect = populateItems(readButton("ButtonSelect", ButtonSelect));
        comboBoxStart = populateItems(readButton("ButtonStart", ButtonStart));
        comboBoxZL = populateItems(readButton("ButtonZL", ButtonL2));
        comboBoxZR = populateItems(readButton("ButtonZR", ButtonR2));
        comboBoxHome = populateItems(readButton("ButtonHome", ButtonInvalid));
        comboBoxPower = populateItems(readButton("ButtonPower", ButtonInvalid));
        comboBoxPowerLong = populateItems(readButton("ButtonPowerLong", ButtonInvalid));
        comboBoxTouch1 = populateItems(readButton("ButtonT1", ButtonInvalid));
        comboBoxTouch2 = populateItems(readButton("ButtonT2", ButtonInvalid));

        touchButton1XEdit = new QLineEdit(this);
        touchButton1XEdit->setClearButtonEnabled(true);
        touchButton1XEdit->setText(settings.value("touchButton1X", "0").toString());
        touchButton1YEdit = new QLineEdit(this);
        touchButton1YEdit->setClearButtonEnabled(true);
        touchButton1YEdit->setText(settings.value("touchButton1Y", "0").toString());

        touchButton2XEdit = new QLineEdit(this);
        touchButton2XEdit->setClearButtonEnabled(true);
        touchButton2XEdit->setText(settings.value("touchButton2X", "0").toString());
        touchButton2YEdit = new QLineEdit(this);
        touchButton2YEdit->setClearButtonEnabled(true);
        touchButton2YEdit->setText(settings.value("touchButton2Y", "0").toString());

        formLayout = new QFormLayout;

        formLayout->addRow(tr("A Button"), comboBoxA);
        formLayout->addRow(tr("B Button"), comboBoxB);
        formLayout->addRow(tr("X Button"), comboBoxX);
        formLayout->addRow(tr("Y Button"), comboBoxY);
        formLayout->addRow(tr("DPad-Up"), comboBoxUp);
        formLayout->addRow(tr("DPad-Down"), comboBoxDown);
        formLayout->addRow(tr("DPad-Left"), comboBoxLeft);
        formLayout->addRow(tr("DPad-Right"), comboBoxRight);
        formLayout->addRow(tr("L Button"), comboBoxL);
        formLayout->addRow(tr("R Button"), comboBoxR);
        formLayout->addRow(tr("Select"), comboBoxSelect);
        formLayout->addRow(tr("Start"), comboBoxStart);
        formLayout->addRow(tr("Home"), comboBoxHome);
        formLayout->addRow(tr("Power"), comboBoxPower);
        formLayout->addRow(tr("Power-Long"), comboBoxPowerLong);
        formLayout->addRow(tr("ZL Button"), comboBoxZL);
        formLayout->addRow(tr("ZR Button"), comboBoxZR);
        formLayout->addRow(tr("Touch Button 1"), comboBoxTouch1);
        formLayout->addRow(tr("Touch Button X"), touchButton1XEdit);
        formLayout->addRow(tr("Touch Button Y"), touchButton1YEdit);
        formLayout->addRow(tr("Touch Button 2"), comboBoxTouch2);
        formLayout->addRow(tr("Touch Button X"), touchButton2XEdit);
        formLayout->addRow(tr("Touch Button Y"), touchButton2YEdit);

        saveButton = new QPushButton(tr("&SAVE"), this);
        closeButton = new QPushButton(tr("&CANCEL"), this);

        layout->addLayout(formLayout);
        layout->addWidget(saveButton);
        layout->addWidget(closeButton);

        connect(touchButton1XEdit, &QLineEdit::textChanged, this,
                [ts](const QString &text)
        {
            touchButton1X = text.toUInt();
            ts->update();
            settings.setValue("touchButton1X", text);
        });
        connect(touchButton1YEdit, &QLineEdit::textChanged, this,
                [ts](const QString &text)
        {
            touchButton1Y = text.toUInt();
            ts->update();
            settings.setValue("touchButton1Y", text);
        });
        connect(touchButton2XEdit, &QLineEdit::textChanged, this,
                [ts](const QString &text)
        {
            touchButton2X = text.toUInt();
            ts->update();
            settings.setValue("touchButton2X", text);
        });
        connect(touchButton2YEdit, &QLineEdit::textChanged, this,
                [ts](const QString &text)
        {
            touchButton2Y = text.toUInt();
            ts->update();
            settings.setValue("touchButton2Y", text);
        });

        connect(saveButton, &QPushButton::pressed, this,
                [this, ts](void)
        {
            GamepadButton a = variantToButton(currentData(comboBoxA));
            hidButtonsAB[0] = a;
            settings.setValue("ButtonA", static_cast<int>(a));
            GamepadButton b = variantToButton(currentData(comboBoxB));
            hidButtonsAB[1] = b;
            settings.setValue("ButtonB", static_cast<int>(b));

            GamepadButton select = variantToButton(currentData(comboBoxSelect));
            hidButtonsMiddle[0] = select;
            settings.setValue("ButtonSelect", static_cast<int>(select));
            GamepadButton start = variantToButton(currentData(comboBoxStart));
            hidButtonsMiddle[1] = start;
            settings.setValue("ButtonStart", static_cast<int>(start));
            GamepadButton right = variantToButton(currentData(comboBoxRight));
            hidButtonsMiddle[2] = right;
            settings.setValue("ButtonRight", static_cast<int>(right));
            GamepadButton left = variantToButton(currentData(comboBoxLeft));
            hidButtonsMiddle[3] = left;
            settings.setValue("ButtonLeft", static_cast<int>(left));
            GamepadButton up = variantToButton(currentData(comboBoxUp));
            hidButtonsMiddle[4] = up;
            settings.setValue("ButtonUp", static_cast<int>(up));
            GamepadButton down = variantToButton(currentData(comboBoxDown));
            hidButtonsMiddle[5] = down;
            settings.setValue("ButtonDown", static_cast<int>(down));
            GamepadButton r = variantToButton(currentData(comboBoxR));
            hidButtonsMiddle[6] = r;
            settings.setValue("ButtonR", static_cast<int>(r));
            GamepadButton l = variantToButton(currentData(comboBoxL));
            hidButtonsMiddle[7] = l;
            settings.setValue("ButtonL", static_cast<int>(l));

            GamepadButton x = variantToButton(currentData(comboBoxX));
            hidButtonsXY[0] = x;
            settings.setValue("ButtonX", static_cast<int>(x));
            GamepadButton y = variantToButton(currentData(comboBoxY));
            hidButtonsXY[1] = y;
            settings.setValue("ButtonY", static_cast<int>(y));

            GamepadButton zr = variantToButton(currentData(comboBoxZR));
            irButtons[0] = zr;
            settings.setValue("ButtonZR", static_cast<int>(zr));
            GamepadButton zl = variantToButton(currentData(comboBoxZL));
            irButtons[1] = zl;
            settings.setValue("ButtonZL", static_cast<int>(zl));

            GamepadButton power = variantToButton(currentData(comboBoxPower));
            powerButton = power;
            settings.setValue("ButtonPower", static_cast<int>(power));
            GamepadButton powerLong = variantToButton(currentData(comboBoxPowerLong));
            powerLongButton = powerLong;
            settings.setValue("ButtonPowerLong", static_cast<int>(powerLong));
            GamepadButton home = variantToButton(currentData(comboBoxHome));
            homeButton = home;
            settings.setValue("ButtonHome", static_cast<int>(home));

            GamepadButton t1 = variantToButton(currentData(comboBoxTouch1));
            touchButton1 = t1;
            settings.setValue("ButtonT1", static_cast<int>(t1));
            GamepadButton t2 = variantToButton(currentData(comboBoxTouch2));
            touchButton2 = t2;
            settings.setValue("ButtonT2", static_cast<int>(t2));
            ts->update();

        });
        connect(closeButton, &QPushButton::pressed, this,
                [this](void)
        {
           this->hide();
        });
    }
};

class Widget : public QWidget
{
private:
    QVBoxLayout *layout;
    QFormLayout *formLayout;
    QListWidget *targetList;
    QLineEdit *newTargetEdit;
    QPushButton *addTargetButton, *removeTargetButton;
    QCheckBox *invertYCheckbox, *invertABCheckbox, *invertXYCheckbox;
    QPushButton *homeButton, *powerButton, *longPowerButton, *remapConfigButton;
    QPushButton *touchScreenToggle;
    TouchScreen *touchScreen;
    RemapConfig *remapConfig;
public:
    Widget(QWidget *parent = nullptr) : QWidget(parent)
    {
        layout = new QVBoxLayout(this);

        // 3DS target management: a list of targets with a per-target enable
        // checkbox, plus add/remove controls below it.
        QGroupBox *targetGroup = new QGroupBox(tr("3DS targets"), this);
        {
            QVBoxLayout *targetGroupLayout = new QVBoxLayout(targetGroup);
            targetList = new QListWidget(targetGroup);
            targetList->setSelectionMode(QAbstractItemView::ExtendedSelection);
            // Compact for a few targets, scrollable once the window would
            // otherwise grow too tall.
            targetList->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
            targetList->setMaximumHeight(160);

            newTargetEdit = new QLineEdit(targetGroup);
            newTargetEdit->setPlaceholderText(tr("IP address"));
            newTargetEdit->setClearButtonEnabled(true);
            addTargetButton = new QPushButton(tr("&Add"), targetGroup);
            removeTargetButton = new QPushButton(tr("R&emove"), targetGroup);

            QHBoxLayout *targetControlsLayout = new QHBoxLayout;
            targetControlsLayout->addWidget(newTargetEdit);
            targetControlsLayout->addWidget(addTargetButton);
            targetControlsLayout->addWidget(removeTargetButton);

            targetGroupLayout->addWidget(targetList);
            targetGroupLayout->addLayout(targetControlsLayout);
        }

        invertYCheckbox = new QCheckBox(this);
        invertABCheckbox = new QCheckBox(this);
        invertXYCheckbox = new QCheckBox(this);
        formLayout = new QFormLayout;

        formLayout->addRow(tr("&Invert Y axis"), invertYCheckbox);
        formLayout->addRow(tr("Invert A<->&B"), invertABCheckbox);
        formLayout->addRow(tr("Invert X<->&Y"), invertXYCheckbox);
        remapConfigButton = new QPushButton(tr("BUTTON &CONFIG"), this);

        homeButton = new QPushButton(tr("&HOME"), this);
        powerButton = new QPushButton(tr("&POWER"), this);
        longPowerButton = new QPushButton(tr("POWER (&long)"), this);
        touchScreenToggle = new QPushButton(this);
        touchScreenToggle->setCheckable(true);

        layout->addWidget(targetGroup);
        layout->addLayout(formLayout);
        layout->addWidget(homeButton);
        layout->addWidget(powerButton);
        layout->addWidget(longPowerButton);
        layout->addWidget(remapConfigButton);
        layout->addWidget(touchScreenToggle);

        connect(addTargetButton, &QPushButton::clicked, this,
                [this](void)
        {
            addTarget();
        });

        connect(newTargetEdit, &QLineEdit::returnPressed, this,
                [this](void)
        {
            addTarget();
        });

        connect(removeTargetButton, &QPushButton::clicked, this,
                [this](void)
        {
            removeSelectedTargets();
        });

        // Any check-state change (enable/disable a target) updates the live
        // target list and is persisted immediately.
        connect(targetList, &QListWidget::itemChanged, this,
                [this](void)
        {
            rebuildTargets();
            persistTargets();
        });

        connect(invertYCheckbox, &QCheckBox::checkStateChanged, this,
                [](Qt::CheckState state)
        {
            switch(state)
            {
                case Qt::Unchecked:
                    yAxisMultiplier = 1;
                    settings.setValue("invertY", false);
                    break;
                case Qt::Checked:
                    yAxisMultiplier = -1;
                    settings.setValue("invertY", true);
                    break;
                default: break;
            }
        });

        connect(invertABCheckbox, &QCheckBox::checkStateChanged, this,
                [](Qt::CheckState state)
        {
            switch(state)
            {
                case Qt::Unchecked:
                    abInverse = false;
                    settings.setValue("invertAB", false);
                    break;
                case Qt::Checked:
                    abInverse = true;
                    settings.setValue("invertAB", true);
                    break;
                default: break;
            }
        });

        connect(invertXYCheckbox, &QCheckBox::checkStateChanged, this,
                [](Qt::CheckState state)
        {
            switch(state)
            {
                case Qt::Unchecked:
                    xyInverse = false;
                    settings.setValue("invertXY", false);
                    break;
                case Qt::Checked:
                    xyInverse = true;
                    settings.setValue("invertXY", true);
                    break;
                default: break;
            }
        });

        connect(homeButton, &QPushButton::pressed, this,
                [](void)
        {
           interfaceButtons |= 1;
           sendFrame();
        });

        connect(homeButton, &QPushButton::released, this,
                [](void)
        {
           interfaceButtons &= ~1u;
           sendFrame();
        });

        connect(powerButton, &QPushButton::pressed, this,
                [](void)
        {
           interfaceButtons |= 2;
           sendFrame();
        });

        connect(powerButton, &QPushButton::released, this,
                [](void)
        {
           interfaceButtons &= ~2u;
           sendFrame();
        });

        connect(longPowerButton, &QPushButton::pressed, this,
                [](void)
        {
           interfaceButtons |= 4;
           sendFrame();
        });

        connect(longPowerButton, &QPushButton::released, this,
                [](void)
        {
           interfaceButtons &= ~4u;
           sendFrame();
        });

        connect(remapConfigButton, &QPushButton::released, this,
                [this](void)
        {
           remapConfig->show();
        });

        connect(touchScreenToggle, &QPushButton::toggled, this,
                [this](bool checked)
        {
            if (checked)
                touchScreen->show();
            else
                touchScreen->hide();
            touchScreenToggle->setText(checked ? tr("&Hide touch screen") : tr("&Show touch screen"));
            settings.setValue("showTouchScreen", checked);
        });

        touchScreen = new TouchScreen(nullptr);
        remapConfig = new RemapConfig(nullptr, touchScreen);
        this->setWindowTitle(tr("InputRedirectionClient-Qt"));

        // Target list. On first run the legacy single "ipAddress" setting is
        // migrated into the new list; afterwards "targetIps" is authoritative
        // (an explicitly empty list counts as authoritative, so removing
        // every target never resurrects the old address).
        {
            QStringList targets = settings.value("targetIps").toStringList();
            if (!settings.contains("targetIps"))
            {
                const QString legacy = settings.value("ipAddress").toString().trimmed();
                QHostAddress legacyAddr;
                if (!legacy.isEmpty() && legacyAddr.setAddress(legacy))
                    targets << legacy;
                // Commit the migration so the new key is authoritative from
                // the next run on.
                settings.setValue("targetIps", targets);
            }
            const QStringList disabled = settings.value("disabledTargetIps").toStringList();
            QSignalBlocker blocker(targetList);
            for (const QString &ip : targets)
            {
                QHostAddress addr;
                if (!addr.setAddress(ip))
                    continue; // skip malformed entries from old configs
                QListWidgetItem *item = new QListWidgetItem(ip);
                item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
                item->setCheckState(disabled.contains(ip) ? Qt::Unchecked : Qt::Checked);
                targetList->addItem(item);
            }
        }
        rebuildTargets();

        invertYCheckbox->setChecked(settings.value("invertY", false).toBool());
        invertABCheckbox->setChecked(settings.value("invertAB", false).toBool());
        invertXYCheckbox->setChecked(settings.value("invertXY", false).toBool());
        // Restore the remembered touch screen visibility (default: shown,
        // like the original build). Only set the button text here — the
        // actual show/hide happens in show() below, once the event loop
        // is about to start.
        touchScreenToggle->setChecked(settings.value("showTouchScreen", true).toBool());
        touchScreenToggle->setText(touchScreenToggle->isChecked()
                ? tr("&Hide touch screen") : tr("&Show touch screen"));
    }

    // Rebuild the global target list from the UI; only checked entries are
    // live targets.
    void rebuildTargets(void)
    {
        targetAddresses.clear();
        for (int i = 0; i < targetList->count(); i++)
        {
            QListWidgetItem *item = targetList->item(i);
            if (item->checkState() != Qt::Checked)
                continue;
            QHostAddress addr;
            if (addr.setAddress(item->text()))
                targetAddresses.append(addr);
        }
    }

    // Persist the full target list (order preserved) plus which entries are
    // currently unchecked, so disabling a target never loses its address.
    void persistTargets(void)
    {
        QStringList ips, disabled;
        for (int i = 0; i < targetList->count(); i++)
        {
            QListWidgetItem *item = targetList->item(i);
            ips << item->text();
            if (item->checkState() != Qt::Checked)
                disabled << item->text();
        }
        settings.setValue("targetIps", ips);
        settings.setValue("disabledTargetIps", disabled);
    }

    void addTarget(void)
    {
        const QString text = newTargetEdit->text().trimmed();
        QHostAddress addr;
        if (!addr.setAddress(text))
        {
            // Not a valid IP literal: keep the text selected so it is easy
            // to correct.
            newTargetEdit->selectAll();
            return;
        }
        for (int i = 0; i < targetList->count(); i++)
        {
            if (targetList->item(i)->text() == text)
            {
                // Already in the list; refuse the duplicate.
                newTargetEdit->selectAll();
                return;
            }
        }
        QListWidgetItem *item = new QListWidgetItem(text);
        item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
        targetList->addItem(item);
        newTargetEdit->clear();
        rebuildTargets();
        persistTargets();
    }

    void removeSelectedTargets(void)
    {
        const QList<QListWidgetItem *> selected = targetList->selectedItems();
        if (selected.isEmpty())
            return;
        for (QListWidgetItem *item : selected)
            delete item; // removes the item from the list widget
        rebuildTargets();
        persistTargets();
    }

    void show(void)
    {
        QWidget::show();
        // Respect the remembered toggle state instead of always showing.
        if (touchScreenToggle->isChecked())
            touchScreen->show();
        remapConfig->hide();
    }

    void closeEvent(QCloseEvent *ev)
    {
        touchScreen->close();
        remapConfig->close();
        ev->accept();
    }

    virtual ~Widget(void)
    {
        lx = ly = rx = ry = 0.0;
        buttons = 0;
        interfaceButtons = 0;
        touchScreenPressed = false;
        sendFrame();
        delete touchScreen;
        delete remapConfig;
    }

};


// ---------------------------------------------------------------------------
// Clean shutdown on SIGINT/SIGTERM.
//
// SDL3 installs its own signal handlers during SDL_Init() which do *not*
// terminate the process, so without this, Ctrl+C and `kill` would leave the
// app running (the old Qt5 build exited via the default signal disposition).
// Signals are routed through a self-pipe into the Qt event loop (write() is
// async-signal-safe), which then quits the application cleanly — running the
// destructors, so QSettings are flushed and SDL is shut down properly.
// ---------------------------------------------------------------------------

static int signalPipeFds[2] = {-1, -1};

static void termSignalHandler(int)
{
    if (signalPipeFds[1] != -1) {
        char byte = 1;
        ssize_t r = ::write(signalPipeFds[1], &byte, 1);
        (void)r;
    }
}

// Must run after SDL_Init() (i.e. after SdlGamepadMonitor is constructed) so
// our handlers override the ones SDL installed.
static void installSignalHandling(QApplication *app)
{
    if (pipe(signalPipeFds) != 0)
        return; // best-effort: keep SDL's behavior if this fails

    fcntl(signalPipeFds[0], F_SETFL, O_NONBLOCK);
    fcntl(signalPipeFds[0], F_SETFD, FD_CLOEXEC);
    fcntl(signalPipeFds[1], F_SETFD, FD_CLOEXEC);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = termSignalHandler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    QSocketNotifier *notifier = new QSocketNotifier(signalPipeFds[0], QSocketNotifier::Read, app);
    QObject::connect(notifier, &QSocketNotifier::activated, app,
            [app](QSocketDescriptor)
    {
        char buffer[64];
        while (::read(signalPipeFds[0], buffer, sizeof(buffer)) > 0) {}
        app->quit();
    });
}


int main(int argc, char *argv[])
{
    QApplication a(argc, argv);
    Widget w;
    SdlGamepadMonitor m(&w);
    installSignalHandling(&a);
    FrameTimer t(&w);
    t.start(50);
    w.show();

    return a.exec();
}