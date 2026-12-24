// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "VulkanMol3DTypes.hpp"
#include "../mol3d/WavefunctionCore.hpp"
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace xdc::gpu3d {

// Standalone surface-free Vulkan 1.2 Compute Service for real-time GTO Wavefunction, Electron Density,
// and Coulomb ESP grid evaluation. Works both inside multi-window GUI sessions and in headless CLI/CTest
// (`QT_QPA_PLATFORM=offscreen`) without requiring a QVulkanWindow surface!
class VulkanOrbitalCompute {
public:
    static VulkanOrbitalCompute& instance();

    VulkanOrbitalCompute();
    ~VulkanOrbitalCompute();

    bool isAvailable() const;
    bool isPhysicalHardwareGpu() const;
    std::string adapterName() const;
    const ComputeTelemetry& lastTelemetry() const { return lastTelemetry_; }

    void shutdown();

    // Evaluates a single Molecular Orbital psi_i(r) onto `inoutGrid` via Vulkan Compute (`orbital_grid.comp`, mode 0).
    // Returns true if genuinely executed on the Vulkan compute pipeline; false if Vulkan compute is unavailable.
    bool evaluateMolecularOrbitalGpu(const mol3d::WavefunctionData& wfn,
                                     int orbitalIndex,
                                     mol3d::VolumetricGrid3D& inoutGrid,
                                     ComputeTelemetry* outTelemetry = nullptr);

    // Evaluates Total Electron Density or Spin Density onto `inoutGrid` via Vulkan Compute (`orbital_grid.comp`, mode 1).
    bool evaluateElectronDensityGpu(const mol3d::WavefunctionData& wfn,
                                    bool spinDensityDifference,
                                    mol3d::VolumetricGrid3D& inoutGrid,
                                    ComputeTelemetry* outTelemetry = nullptr);

    // Evaluates true Wavefunction Coulomb ESP V_ESP(r_v) at arbitrary surface vertices on GPU (`orbital_grid.comp`, mode 2).
    bool evaluateWavefunctionCoulombEspGpu(const mol3d::WavefunctionData& wfn,
                                           const mol3d::VolumetricGrid3D& wfnSpaceDensityGrid,
                                           const std::vector<mol3d::SurfaceVertex3D>& displayVertices,
                                           std::vector<float>& outPotentialsAu,
                                           ComputeTelemetry* outTelemetry = nullptr);

private:
    bool ensureInitializedLocked();

    struct Impl;
    std::unique_ptr<Impl> impl_;
    mutable std::mutex mtx_;
    ComputeTelemetry lastTelemetry_{};
};

} // namespace xdc::gpu3d
