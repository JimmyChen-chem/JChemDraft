// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "Mol3DTypes.hpp"
#include "WavefunctionCore.hpp"
#include <QtPlugin>
#include <memory>
#include <string>
#include <vector>

namespace xdc::mol3d {

inline constexpr int kWavefunctionPluginApiVersion = 200;

// Stable modular plugin interface for both built-in format readers and dynamically loaded Qt plugins
// (`Contents/PlugIns/jchemdraft/wavefunction` on macOS, `plugins/wavefunction` on Linux/Windows).
class IWavefunctionFormatPlugin {
public:
    virtual ~IWavefunctionFormatPlugin() = default;

    virtual int apiVersion() const { return kWavefunctionPluginApiVersion; }
    virtual std::string pluginId() const = 0;
    virtual std::string displayName() const = 0;
    virtual std::vector<std::string> supportedExtensions() const = 0;

    virtual bool canParseFile(const std::string& filePath,
                              const std::string& headerPreview) const = 0;

    virtual bool parseWavefunction(const std::string& filePath,
                                   WavefunctionData& outWavefunction,
                                   std::string* outError = nullptr) const = 0;
};

} // namespace xdc::mol3d

#define JCHEMDRAFT_WAVEFUNCTION_PLUGIN_IID "com.jimmy.jchemdraft.WavefunctionFormatPlugin/2.0"
Q_DECLARE_INTERFACE(xdc::mol3d::IWavefunctionFormatPlugin, JCHEMDRAFT_WAVEFUNCTION_PLUGIN_IID)

namespace xdc::mol3d {

class WavefunctionPluginRegistry {
public:
    static WavefunctionPluginRegistry& instance();

    void registerStaticPlugin(std::unique_ptr<IWavefunctionFormatPlugin> plugin);
    int scanTrustedDynamicPluginDirectories();

    std::vector<const IWavefunctionFormatPlugin*> plugins() const;

    // Loads any supported wavefunction / checkpoint / cube file into `outWavefunction`
    bool loadWavefunctionFile(const std::string& filePath,
                              WavefunctionData& outWavefunction,
                              std::string* outError = nullptr) const;

    // Direct in-memory parsers exposed for deterministic unit testing and subprocess bridges
    static bool parseGaussianFchkText(const std::string& text, WavefunctionData& outWfn, std::string* outError = nullptr);
    static bool parseMoldenText(const std::string& text, WavefunctionData& outWfn,
                                std::string* outError = nullptr, bool forceOrcaDialect = false,
                                bool forceXtbValenceModel = false);
    static bool parseOrcaJsonBytes(const std::string& jsonBytes, WavefunctionData& outWfn, std::string* outError = nullptr);
    static bool parseWfnText(const std::string& text, WavefunctionData& outWfn, std::string* outError = nullptr);
    static bool parseWfxText(const std::string& text, WavefunctionData& outWfn, std::string* outError = nullptr);
    static bool parseGaussianCubeText(const std::string& text, WavefunctionData& outWfn, std::string* outError = nullptr);
    static bool parseOrcaOutWavefunctionText(const std::string& text, WavefunctionData& outWfn, std::string* outError = nullptr);

    // Converts a WavefunctionData's nuclear frame into a standalone Mol3DDocument (when opening a .fchk/.molden/.chk/.gbw/.cube directly)
    static Mol3DDocument documentFromWavefunction(const WavefunctionData& wfn);

    // External tool discovery for Gaussian `formchk` and ORCA `orca_2json` / `orca_2mkl`
    static std::string locateFormchkExecutable();
    static std::string locateOrca2JsonExecutable();
    static std::string locateOrca2MklExecutable();

private:
    WavefunctionPluginRegistry();
    std::vector<std::unique_ptr<IWavefunctionFormatPlugin>> staticPlugins_;
    std::vector<IWavefunctionFormatPlugin*> dynamicPlugins_;
    bool scannedDynamic_ = false;
};

} // namespace xdc::mol3d
