#pragma once

#include <QDialog>
#include <QElapsedTimer>

class frmMain;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;

class XyProbeDialog : public QDialog
{
    Q_OBJECT

public:
    explicit XyProbeDialog(frmMain *main);
    void reject() override;
    static constexpr int CommandIndex = -120;

signals:
    void interrupted();

private:
    void updateStatus(const QString &status);
    void updateStartButtons();
    void probe(bool macro);
    bool probeAxis(QChar axis, int sign, double travel, double retract, double feed, double &hitPosition);
    bool moveWithOpenProbe(QChar axis, double distance);
    QString probeMove(QChar axis, double distance, double feed);
    QString exchange(const QString &command, int timeout = 4000);
    bool waitForReleasedProbe();
    void finish(const QString &message);
    void stop(const QString &message);

    frmMain *m_main;
    QComboBox *m_direction;
    QDoubleSpinBox *m_diameter;
    QDoubleSpinBox *m_travel;
    QDoubleSpinBox *m_feed;
    QDoubleSpinBox *m_macroYTravel;
    QDoubleSpinBox *m_macroXClearance;
    QDoubleSpinBox *m_macroYDescent;
    QDoubleSpinBox *m_macroXTravel;
    QDoubleSpinBox *m_macroYRetraction;
    QDoubleSpinBox *m_pcbOffsetX;
    QDoubleSpinBox *m_pcbOffsetY;
    QLabel *m_pinLabel;
    QLabel *m_result;
    QPushButton *m_start;
    QPushButton *m_macroStart;
    QPushButton *m_close;
    QElapsedTimer m_lastStatus;
    int m_pinTest = 0;
    bool m_idle = false;
    bool m_contact = false;
    bool m_spindleOn = false;
    bool m_running = false;
    bool m_canBeMoving = false;
    bool m_stopped = false;
};
