#pragma once

#include <QColor>
#include <QQuickFramebufferObject>
#include <QString>
#include <QVariantList>

#include <cstdint>
#include <vector>

namespace cockpit {
struct CockpitArena;
struct Vertex4D;
}

class CockpitBackend;

// Stage v2.0 luminous OpenGL viewport.
//   GUI thread : camera / 4D-rotation *targets*, hero poses per scene, label anchors.
//   Render thread : spring-damped camera, geometry crossfades, HDR glow pipeline (geometry-shader
//   geodesic lines + radial orbs + bloom + ACES), live projection of 3D caption anchors.
class StageGlItem : public QQuickFramebufferObject {
    Q_OBJECT
    Q_PROPERTY(QObject *backend READ backend WRITE setBackend NOTIFY backendChanged)
    Q_PROPERTY(QColor accentColor READ accentColor WRITE setAccentColor NOTIFY accentColorChanged)
    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor NOTIFY backgroundColorChanged)
    Q_PROPERTY(float yaw READ yaw WRITE setYaw NOTIFY cameraChanged)
    Q_PROPERTY(float pitch READ pitch WRITE setPitch NOTIFY cameraChanged)
    Q_PROPERTY(float zoom READ zoom WRITE setZoom NOTIFY cameraChanged)
    Q_PROPERTY(float rotXW READ rotXW WRITE setRotXW NOTIFY cameraChanged)
    Q_PROPERTY(float rotYW READ rotYW WRITE setRotYW NOTIFY cameraChanged)
    Q_PROPERTY(float rotZW READ rotZW WRITE setRotZW NOTIFY cameraChanged)
    Q_PROPERTY(bool autoOrbit READ autoOrbit WRITE setAutoOrbit NOTIFY cameraChanged)
    Q_PROPERTY(int vertexCount READ vertexCount NOTIFY statsChanged)
    Q_PROPERTY(int edgeCount READ edgeCount NOTIFY statsChanged)
    Q_PROPERTY(QString shaderStatus READ shaderStatus NOTIFY shaderStatusChanged)
    Q_PROPERTY(double frameRate READ frameRate NOTIFY frameRateChanged)
    Q_PROPERTY(QVariantList labelAnchors READ labelAnchors WRITE setLabelAnchors NOTIFY labelAnchorsChanged)
    Q_PROPERTY(int labelVertexCount READ labelVertexCount WRITE setLabelVertexCount NOTIFY labelAnchorsChanged)
    Q_PROPERTY(int labelFrame READ labelFrame NOTIFY labelFrameChanged)

public:
    explicit StageGlItem(QQuickItem *parent = nullptr);

    Renderer *createRenderer() const override;

    QObject *backend() const;
    void setBackend(QObject *b);

    QColor accentColor() const { return m_accentColor; }
    void setAccentColor(const QColor &c);

    QColor backgroundColor() const { return m_backgroundColor; }
    void setBackgroundColor(const QColor &c);

    float yaw() const { return m_yaw; }
    void setYaw(float v);
    float pitch() const { return m_pitch; }
    void setPitch(float v);
    float zoom() const { return m_zoom; }
    void setZoom(float v);
    float rotXW() const { return m_rotXW; }
    void setRotXW(float v);
    float rotYW() const { return m_rotYW; }
    void setRotYW(float v);
    float rotZW() const { return m_rotZW; }
    void setRotZW(float v);
    bool autoOrbit() const { return m_autoOrbit; }
    void setAutoOrbit(bool v);

    int vertexCount() const { return m_vertexCount; }
    int edgeCount() const { return m_edgeCount; }
    QString shaderStatus() const { return m_shaderStatus; }
    double frameRate() const { return m_frameRate; }

    QVariantList labelAnchors() const { return m_labelAnchors; }
    void setLabelAnchors(const QVariantList &anchors);
    int labelVertexCount() const { return m_labelVertexCount; }
    void setLabelVertexCount(int n);
    int labelFrame() const { return m_labelFrame; }

    // Live projected caption positions (item-local logical px); index = anchor index.
    Q_INVOKABLE qreal labelX(int i) const;
    Q_INVOKABLE qreal labelY(int i) const;
    Q_INVOKABLE qreal labelOpacity(int i) const;

    Q_INVOKABLE void orbitDelta(float dx, float dy);
    Q_INVOKABLE void fling(float vx, float vy);           // release velocity (px/s) -> inertial glide
    Q_INVOKABLE void rotate4D(float dx, float dy);        // right-drag / 2-finger pan -> XW / YW planes
    Q_INVOKABLE void twistZW(float degrees);              // 2-finger twist -> ZW plane
    Q_INVOKABLE void pinchScale(float factor);
    Q_INVOKABLE void resetCamera();

    CockpitBackend *typedBackend() const { return m_backend; }
    void reportRenderStats(int verts, int edges, const QString &shaderStatus);

    // Consistent seqlock snapshot of the active geometry slot (shared by renderer + GUI-side stats).
    static bool snapshotArenaGeometry(const cockpit::CockpitArena *arena,
                                      std::vector<cockpit::Vertex4D> *verts,
                                      std::vector<uint32_t> *edges,
                                      uint32_t *vertexFormat = nullptr);

    // Render-thread hand-off (called from Renderer::synchronize while the GUI thread is blocked).
    struct LabelPoint { float x = 0, y = 0, opacity = 0; };
    std::vector<int> labelAnchorVertices() const { return m_anchorVertices; }
    void publishLabelPoints(const std::vector<LabelPoint> &pts, double fps);

signals:
    void backendChanged();
    void accentColorChanged();
    void backgroundColorChanged();
    void cameraChanged();
    void statsChanged();
    void shaderStatusChanged();
    void frameRateChanged();
    void labelAnchorsChanged();
    void labelFrameChanged();

private:
    void refreshStatsFromArena();
    void applyHeroPose(bool force);
    void recordOrbitTelemetry();

    CockpitBackend *m_backend = nullptr;
    QColor m_accentColor = QColor(QStringLiteral("#FFD60A"));
    QColor m_backgroundColor = QColor(QStringLiteral("#0a1020"));
    float m_yaw = 0.52f;
    float m_pitch = 0.30f;
    float m_zoom = 1.0f;
    float m_rotXW = 0.35f;
    float m_rotYW = 0.22f;
    float m_rotZW = 0.10f;
    bool m_autoOrbit = true;
    int m_vertexCount = 0;
    int m_edgeCount = 0;
    QString m_shaderStatus = QStringLiteral("default");
    double m_frameRate = 0.0;
    int m_heroScene = -1;
    int m_heroPolytope = -1;
    qint64 m_lastOrbitTelemetryMs = 0;

    QVariantList m_labelAnchors;
    std::vector<int> m_anchorVertices;
    int m_labelVertexCount = 0;
    std::vector<LabelPoint> m_labelPoints;
    int m_labelFrame = 0;
};
