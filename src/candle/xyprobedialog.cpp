#include "xyprobedialog.h"

#include "frmmain.h"
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEventLoop>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QTimer>

namespace {
const QString Number = "[+-]?(?:\\d+(?:\\.\\d*)?|\\.\\d+)";
const QString Coordinates = QString("(%1),(%1),(%1)(?:,%1)*").arg(Number);
const QRegularExpression G92("\\[G92:" + Coordinates + "\\]");
const QRegularExpression ProbeHit("\\[PRB:" + Coordinates + ":1\\]");
const QRegularExpression ProbeClear("\\[PRB:" + Coordinates + ":0\\]");
const QRegularExpression ReportInches("(?:^|; )\\$13\\s*=\\s*([01])(?:[; (]|$)");
const QRegularExpression ParserState(QString(
    "\\[GC:(G[01]) (G5[4-9]) .*\\b(G2[01]) (G9[01]) G94 .*\\bM5\\b.*\\bF(%1)\\b[^\\]]*\\]").arg(Number));
const QRegularExpression Pins(R"(\|Pn:([^|>]+))");
const QRegularExpression SpindleRunning(R"(\|A:[^|>]*[SC])");

bool acknowledged(const QString &response)
{
    return (response == "ok" || response.endsWith("; ok")) && !response.contains("ALARM");
}
}

XyProbeDialog::XyProbeDialog(frmMain *main) : QDialog(main), m_main(main)
{
    setObjectName("xyProbeDialog");
    setWindowTitle(tr("Set XY work zero"));
    auto *layout = new QFormLayout(this);
    auto *instructions = new QLabel(tr(
        "With the spindle off, jog a cylindrical probe or a straight tool close to the inside face of the angle bracket "
        "at the correct Z height before opening this window. Connect the Z-probe clips to the tool and the bracket. "
        "With the axes stationary, briefly close and reopen the probe circuit to test the input. "
        "Enter the measured contact diameter. Use the direction selector for single-axis probing."));
    instructions->setWordWrap(true);
    instructions->setMinimumWidth(420);
    layout->addRow(instructions);

    m_direction = new QComboBox;
    m_direction->setObjectName("xyProbeDirection");
    m_direction->addItems({tr("Choose axis and direction"), "X−", "X+", "Y−", "Y+"});
    layout->addRow(tr("Toward the bracket"), m_direction);

    auto addNumber = [layout](const QString &label, const char *name, const QString &suffix,
                              int decimals, double minimum, double maximum, double value) {
        auto *input = new QDoubleSpinBox;
        input->setObjectName(name);
        input->setDecimals(decimals);
        input->setRange(minimum, maximum);
        input->setSuffix(suffix);
        input->setValue(value);
        layout->addRow(label, input);
        return input;
    };
    m_diameter = addNumber(tr("Contact diameter"), "xyProbeDiameter", tr(" mm"), 3, 0, 30, 3.175);
    m_travel = addNumber(tr("Max. single-axis travel"), "xyProbeTravel", tr(" mm"), 2, 0.1, 10, 3);
    m_feed = addNumber(tr("Probe feed"), "xyProbeFeed", tr(" mm/min"), 0, 5, 50, 20);

    auto addSavedDistance = [this, &addNumber](const QString &label, const char *name, const QString &key,
                                                int decimals, double minimum, double maximum, double defaultValue) {
        auto *input = addNumber(label, name, tr(" mm"), decimals, minimum, maximum,
                                m_main->m_storage.value(key, defaultValue).toDouble());
        input->setKeyboardTracking(false);
        connect(input, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, key](double value) {
            m_main->m_storage.setValue(key, value);
        });
        return input;
    };
    m_macroYTravel = addSavedDistance(tr("Macro: initial Y− search"), "xyProbeMacroYTravel",
                                      "XYProbe/macroYTravel", 2, 0.1, 60, 3);
    m_macroYRetraction = addSavedDistance(tr("Macro Y+ retraction"), "xyProbeMacroYRetraction",
                                          "XYProbe/macroYRetraction", 2, 0.1, 10, 3);
    m_macroXClearance = addSavedDistance(tr("Macro: X+ clearance travel"), "xyProbeMacroXClearance",
                                         "XYProbe/macroXClearance", 2, 0, 60, 0);
    m_macroYDescent = addSavedDistance(tr("Macro: Y− travel after X+"), "xyProbeMacroYDescent",
                                       "XYProbe/macroYDescent", 2, 0, 60, 0);
    m_macroXTravel = addSavedDistance(tr("Macro: final X− search"), "xyProbeMacroXTravel",
                                      "XYProbe/macroXSearch", 2, 0, 60, 0);
    m_pcbOffsetX = addSavedDistance(tr("PCB origin offset X"), "xyProbeOffsetX", "XYProbe/pcbOriginX", 3, -9999, 9999, 0);
    m_pcbOffsetY = addSavedDistance(tr("PCB origin offset Y"), "xyProbeOffsetY", "XYProbe/pcbOriginY", 3, -9999, 9999, 0);
    auto *offsetHint = new QLabel(tr("Measure from the probed face to PCB zero. Use + or − according to the axis direction. The offsets are saved in this profile."));
    offsetHint->setWordWrap(true);
    layout->addRow(offsetHint);

    auto *macroHint = new QLabel(tr(
        "Align the tool with the short end of the spacer from +Y at side-contact height. "
        "The macro probes Y−, retracts Y+, moves X+ around the spacer and Y− along it, "
        "then probes X− into its right face. Enter the travel distances for your setup. Z stays fixed."));
    macroHint->setWordWrap(true);
    layout->addRow(macroHint);

    m_pinLabel = new QLabel(tr("Waiting for a controller status report…"));
    m_pinLabel->setObjectName("xyProbePin");
    layout->addRow(tr("Probe input"), m_pinLabel);
    m_result = new QLabel;
    m_result->setObjectName("xyProbeResult");
    m_result->setWordWrap(true);
    layout->addRow(m_result);
    m_start = new QPushButton(tr("Probe and set work zero"));
    m_start->setObjectName("xyProbeStart");
    m_start->setProperty("requiresMotionPermission", true);
    m_start->setAutoDefault(false);
    m_macroStart = new QPushButton(tr("Run XY homing macro"));
    m_macroStart->setObjectName("xyProbeMacroStart");
    m_macroStart->setProperty("requiresMotionPermission", true);
    m_macroStart->setAutoDefault(false);
    layout->addRow(m_macroStart);
    m_close = new QPushButton(tr("Close"));
    m_close->setObjectName("xyProbeClose");
    m_close->setAutoDefault(false);
    layout->addRow(m_close, m_start);

    connect(m_main, &frmMain::statusReceived, this, &XyProbeDialog::updateStatus);
    connect(m_main, &frmMain::deviceStateChanged, this, [this](int state) {
        if (state == -1 || state == frmMain::DeviceUnknown) {
            m_lastStatus.invalidate();
            m_pinTest = 0;
            if (m_running) stop(tr("Controller connection or state was lost. Check the console."));
        }
        updateStartButtons();
    });
    connect(m_direction, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &XyProbeDialog::updateStartButtons);
    for (auto *input : {m_diameter, m_macroXClearance, m_macroYDescent, m_macroXTravel}) {
        connect(input, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &XyProbeDialog::updateStartButtons);
    }
    auto *freshnessTimer = new QTimer(this);
    connect(freshnessTimer, &QTimer::timeout, this, &XyProbeDialog::updateStartButtons);
    freshnessTimer->start(250);
    connect(m_start, &QPushButton::clicked, this, [this] { probe(false); });
    connect(m_macroStart, &QPushButton::clicked, this, [this] { probe(true); });
    connect(m_close, &QPushButton::clicked, this, &XyProbeDialog::reject);
    updateStartButtons();
}

void XyProbeDialog::reject()
{
    if (m_running) {
        if (!m_stopped) stop(tr("Cycle stopped. Check the console and machine position before continuing."));
        return;
    }
    QDialog::reject();
}

void XyProbeDialog::updateStatus(const QString &status)
{
    m_lastStatus.start();
    m_idle = status.startsWith("<Idle|") || status == "<Idle>";
    const QString pins = Pins.match(status).captured(1);
    m_contact = pins.contains('P');
    m_spindleOn = status.contains(SpindleRunning);
    if (!m_running) {
        if (!m_idle || m_spindleOn) m_pinTest = 0;
        else if (m_pinTest == 0 && !m_contact) m_pinTest = 1;
        else if (m_pinTest == 1 && m_contact) m_pinTest = 2;
        else if (m_pinTest == 2 && !m_contact) m_pinTest = 3;
    } else if (!m_stopped && (m_spindleOn || (!m_idle && !(m_canBeMoving && status.startsWith("<Run|"))))) {
        stop(tr("Controller left the probing state. Check the console."));
    }
    const QString pinState = m_contact ? tr("Contact") : tr("Open");
    m_pinLabel->setText(m_pinTest == 3 ? tr("%1 • test passed").arg(pinState) : pinState);
    updateStartButtons();
}

void XyProbeDialog::updateStartButtons()
{
    const bool fresh = m_lastStatus.isValid() && m_lastStatus.elapsed() < 2000;
    if (!fresh && m_lastStatus.isValid()) {
        m_pinTest = 0;
        m_pinLabel->setText(tr("Waiting for a fresh controller status report…"));
    }
    const bool ready = !m_running && fresh && m_idle && !m_spindleOn && !m_contact
        && m_pinTest == 3 && m_diameter->value() > 0;
    m_start->setEnabled(ready && m_direction->currentIndex() > 0);
    m_macroStart->setEnabled(ready && m_macroXClearance->value() > 0
        && m_macroYDescent->value() > 0 && m_macroXTravel->value() > 0);
}

QString XyProbeDialog::exchange(const QString &command, int timeout)
{
    if (m_stopped || !m_main->m_currentConnection->isConnected() || !m_main->m_resetCompleted) return {};
    QEventLoop loop;
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QString response;
    connect(&watchdog, &QTimer::timeout, &loop, &QEventLoop::quit);
    connect(m_main, &frmMain::responseReceived, &loop, [&](const QString &sent, int index, const QString &data) {
        if (index == CommandIndex && sent == command) {
            response = data;
            loop.quit();
        }
    });
    connect(this, &XyProbeDialog::interrupted, &loop, &QEventLoop::quit);
    watchdog.start(timeout);
    m_main->sendCommand(command, CommandIndex);
    loop.exec();
    if (!watchdog.isActive() && !m_stopped) {
        stop(tr("Controller response timed out. Check the console and machine position."));
    }
    return response;
}

bool XyProbeDialog::waitForReleasedProbe()
{
    QEventLoop loop;
    QTimer watchdog;
    watchdog.setSingleShot(true);
    bool released = false;
    connect(&watchdog, &QTimer::timeout, &loop, &QEventLoop::quit);
    connect(m_main, &frmMain::statusReceived, &loop, [&] {
        if (m_stopped || (m_idle && !m_contact)) {
            released = !m_stopped;
            loop.quit();
        }
    });
    connect(this, &XyProbeDialog::interrupted, &loop, &QEventLoop::quit);
    watchdog.start(4000);
    loop.exec();
    return released;
}

void XyProbeDialog::probe(bool macro)
{
    if (!(macro ? m_macroStart : m_start)->isEnabled()) return;
    if (!m_main->m_currentConnection->isConnected() || !m_main->m_resetCompleted || m_main->m_reseting
        || m_main->m_homing || m_main->m_sdRun || m_main->m_senderState != frmMain::SenderStopped
        || m_main->m_deviceState != frmMain::DeviceIdle || !m_main->m_commands.isEmpty()
        || !m_main->m_queue.isEmpty() || !m_main->m_jogVector.isNull()) {
        m_result->setText(tr("Wait for the connected controller and sender to become idle."));
        return;
    }

    QScopedValueRollback<bool> lock(m_main->m_xyProbing, true);
    m_running = true;
    m_stopped = false;
    m_start->setEnabled(false);
    m_macroStart->setEnabled(false);
    m_direction->setEnabled(false);
    m_diameter->setEnabled(false);
    m_travel->setEnabled(false);
    m_feed->setEnabled(false);
    m_macroYTravel->setEnabled(false);
    m_macroXClearance->setEnabled(false);
    m_macroYDescent->setEnabled(false);
    m_macroXTravel->setEnabled(false);
    m_macroYRetraction->setEnabled(false);
    m_pcbOffsetX->setEnabled(false);
    m_pcbOffsetY->setEnabled(false);
    m_close->setText(tr("Stop cycle"));
    m_result->setText(tr("Checking controller settings…"));

    struct ProbeStep {
        int axis;
        int sign;
        double travel;
        double retract;
    };
    const int direction = m_direction->currentIndex() - 1;
    const double feed = m_feed->value();
    const double travel = m_travel->value();
    const double radius = m_diameter->value() / 2;
    const double xClearance = m_macroXClearance->value();
    const double yDescent = m_macroYDescent->value();
    const double pcbOffsets[] = {m_pcbOffsetX->value(), m_pcbOffsetY->value()};
    const QList<ProbeStep> steps = macro
        ? QList<ProbeStep>{{1, -1, m_macroYTravel->value(), m_macroYRetraction->value()}, {0, -1, m_macroXTravel->value(), 1}}
        : QList<ProbeStep>{{direction / 2, direction % 2 == 0 ? -1 : 1, travel, 1}};

    const auto settings = exchange("$$");
    const auto units = ReportInches.match(settings);
    const auto parser = exchange("$G");
    const auto modes = ParserState.match(parser);
    const auto offsets = exchange("$#");
    const auto g92 = G92.match(offsets);
    if (!acknowledged(settings) || !units.hasMatch() || !acknowledged(parser) || !modes.hasMatch()
        || (modes.captured(1) == "G1" && modes.captured(5).toDouble() <= 0)
        || !acknowledged(offsets) || !g92.hasMatch()) {
        finish(tr("The cycle requires GRBL status reporting, spindle off (M5), and G0 or G1 in G94 feed mode."));
        return;
    }
    if (!m_lastStatus.isValid() || m_lastStatus.elapsed() >= 2000 || !m_idle || m_contact || m_spindleOn) {
        finish(tr("The controller must be idle with the spindle off and the probe input open."));
        return;
    }

    const double reportScale = units.captured(1) == "1" ? 25.4 : 1;
    const double commandScale = modes.captured(3) == "G20" ? 25.4 : 1;
    const auto restore = QString("%1 %2 %3 G94 F%4")
        .arg(modes.captured(1), modes.captured(3), modes.captured(4), modes.captured(5));
    QStringList axes;
    for (const auto &step : steps) {
        const QChar letter = step.axis == 0 ? 'X' : 'Y';
        double hitPosition = 0;
        const bool reachedFace = !macro || step.axis != 0
            || (moveWithOpenProbe('X', xClearance) && moveWithOpenProbe('Y', -yDescent));
        if (!reachedFace || !probeAxis(letter, step.sign, step.travel, step.retract, feed, hitPosition)) {
            const QString failure = m_result->text();
            if (!m_stopped && !acknowledged(exchange(restore))) {
                finish(failure + tr(" Parser modes could not be restored. Check the console."));
            } else {
                finish(failure);
            }
            return;
        }
        const double g92Offset = g92.captured(step.axis + 1).toDouble();
        const double zero = ((hitPosition - g92Offset) * reportScale + step.sign * radius
                             + pcbOffsets[step.axis]) / commandScale;
        axes << QString("%1%2").arg(letter).arg(zero, 0, 'f', 5);
    }

    const bool restored = acknowledged(exchange(restore));
    if (!restored || !m_lastStatus.isValid() || m_lastStatus.elapsed() >= 2000
        || !m_idle || m_contact || m_spindleOn) {
        finish(tr("Probe release or parser restoration could not be confirmed. Work zero was not changed."));
        return;
    }

    // Both contact positions are available before the macro writes either axis.
    if (macro) axes.swapItemsAt(0, 1);
    const auto written = exchange(QString("G10 L2 P0 %1").arg(axes.join(' ')));
    if (!acknowledged(written)) {
        finish(tr("The work offset write could not be confirmed. Check the console."));
        return;
    }
    if (macro) {
        finish(tr("X and Y zero set together in %1 using the PCB offsets.").arg(modes.captured(2)));
    } else {
        const int axis = steps.first().axis;
        finish(tr("%1 zero set in %2 with PCB offset %3 mm. Retracted 1 mm from the bracket.")
            .arg(axis == 0 ? 'X' : 'Y').arg(modes.captured(2), QLocale().toString(pcbOffsets[axis], 'f', 3)));
    }
}

QString XyProbeDialog::probeMove(QChar axis, double distance, double feed)
{
    const auto command = QString("G21 G91 G94 G38.3 %1%2 F%3").arg(axis).arg(distance, 0, 'f', 3).arg(feed);
    m_canBeMoving = true;
    const auto response = exchange(command, qRound(60000 * qAbs(distance) / feed) + 6000);
    m_canBeMoving = false; // GRBL acknowledges this command after the probe cycle completes.
    return response;
}

bool XyProbeDialog::moveWithOpenProbe(QChar axis, double distance)
{
    const auto direction = QString("%1%2").arg(axis).arg(distance > 0 ? '+' : '-');
    m_result->setText(tr("Moving around the spacer in %1…").arg(direction));
    const auto response = probeMove(axis, distance, 50);
    if (m_stopped) return false;

    if (!acknowledged(response) || !ProbeClear.match(response).hasMatch()) {
        m_result->setText(tr("Clearance move in %1 did not complete with the probe open. Work zero was not changed.")
            .arg(direction));
        return false;
    }
    if (!waitForReleasedProbe()) {
        if (!m_stopped) m_result->setText(tr("Probe input did not remain open after %1. Work zero was not changed.")
            .arg(direction));
        return false;
    }
    return true;
}

bool XyProbeDialog::probeAxis(QChar axis, int sign, double travel, double retract, double feed, double &hitPosition)
{
    m_result->setText(tr("Probing %1…").arg(axis));
    const auto response = probeMove(axis, travel * sign, feed);
    if (m_stopped) return false;

    const auto hit = ProbeHit.match(response);
    if (!acknowledged(response) || !hit.hasMatch()) {
        m_result->setText(tr("No valid contact was reported on %1. Work zero was not changed.").arg(axis));
        return false;
    }

    m_result->setText(tr("Retracting along %1…").arg(axis));
    m_canBeMoving = true;
    const auto retraction = QString("G21 G91 G94 G1 %1%2 F%3").arg(axis).arg(-sign * retract, 0, 'f', 3).arg(feed);
    if (!acknowledged(exchange(retraction))
        || !acknowledged(exchange("G4 P0", qRound(60000 * retract / feed) + 6000))) {
        if (!m_stopped) stop(tr("Retraction could not be confirmed. Check the console and machine position."));
        return false;
    }
    m_canBeMoving = false;
    if (!waitForReleasedProbe()) {
        if (!m_stopped) m_result->setText(tr("Probe did not release on %1. Work zero was not changed.").arg(axis));
        return false;
    }
    hitPosition = hit.captured(axis == 'X' ? 1 : 2).toDouble();
    return true;
}

void XyProbeDialog::finish(const QString &message)
{
    m_running = false;
    m_canBeMoving = false;
    m_pinTest = 0;
    m_direction->setEnabled(true);
    m_diameter->setEnabled(true);
    m_travel->setEnabled(true);
    m_feed->setEnabled(true);
    m_macroYTravel->setEnabled(true);
    m_macroXClearance->setEnabled(true);
    m_macroYDescent->setEnabled(true);
    m_macroXTravel->setEnabled(true);
    m_macroYRetraction->setEnabled(true);
    m_pcbOffsetX->setEnabled(true);
    m_pcbOffsetY->setEnabled(true);
    m_close->setText(tr("Close"));
    if (!m_stopped) m_result->setText(message);
    updateStartButtons();
}

void XyProbeDialog::stop(const QString &message)
{
    if (m_stopped) return;
    m_stopped = true;
    m_result->setText(message);
    emit interrupted();
    if (m_canBeMoving && m_main->m_currentConnection->isConnected() && !m_main->m_reseting) {
        m_canBeMoving = false;
        m_main->grblReset();
    }
}
