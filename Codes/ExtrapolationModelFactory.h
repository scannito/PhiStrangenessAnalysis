#pragma once

#include "ExtrapConfigManager.h"
#include "Logger.h"

#include "Math/Functor.h"
#include "Math/Integrator.h"
#include "TF1.h"
#include "TMath.h"

#include <cmath>
#include <format>
#include <string_view>
#include <memory>
#include <stdexcept>
#include <string>

class ExtrapolationModelFactory
{
 public:
  // Purely static Factory
  ExtrapolationModelFactory() = delete;

  // MAIN FACTORY METHOD
  // Creates a dynamically configured TF1 based on the ExtrapConfig structure
  // The model named f<Model>_<suffix>: every TF1 registers itself in gROOT->GetListOfFunctions(), and the correlation
  // tasks build one per particle, delta-y and multiplicity class (and a second for a high fit), each cloned into the
  // extended spectrum and an overlay canvas; under one name per model they would pile up there - the rule in CLAUDE.md
  // about ROOT's global lists, which cost a segfault once already through TCanvas. Named here, before anything clones
  // it, so the unique name propagates to every copy; the same name is the fit's name in the messages.
  static std::unique_ptr<TF1> CreateModel(const AnalysisStructures::ExtrapConfig& config, double histMaxVal, std::string_view suffix)
  {
    std::unique_ptr<TF1> f1;

    const auto [dMin, dMax] = config.domainRange;

    if (config.model == "LevyTsallis") {
      f1 = std::make_unique<TF1>(std::format("fLevyTsallis_{}", suffix).c_str(), LevyTsallisFunc, dMin, dMax, 4);
      ConfigureTF1(f1.get(), config, histMaxVal, {"mass", "n", "T", "norm"});
    } else if (config.model == "BoseEinstein") {
      f1 = std::make_unique<TF1>(std::format("fBoseEinstein_{}", suffix).c_str(), BoseEinsteinFunc, dMin, dMax, 3);
      ConfigureTF1(f1.get(), config, histMaxVal, {"mass", "T", "norm"});
    } else if (config.model == "BlastWave") {
      f1 = std::make_unique<TF1>(std::format("fBlastWave_{}", suffix).c_str(), BlastWaveFunc, dMin, dMax, 5);
      ConfigureTF1(f1.get(), config, histMaxVal, {"mass", "beta", "temp", "n", "norm"});
    } else if (config.model == "MtExponential") {
      f1 = std::make_unique<TF1>(std::format("fMtExp_{}", suffix).c_str(), MtExponentialFunc, dMin, dMax, 3);
      ConfigureTF1(f1.get(), config, histMaxVal, {"mass", "T", "norm"});
    } else if (config.model == "PtExponential") {
      f1 = std::make_unique<TF1>(std::format("fPtExp_{}", suffix).c_str(), PtExponentialFunc, dMin, dMax, 2);
      ConfigureTF1(f1.get(), config, histMaxVal, {"T", "norm"}); // No mass parameter required for PtExponential
    } else {
      throw std::runtime_error(std::format("[FATAL] ExtrapolationModelFactory, '{}': unknown model '{}' in {}.", suffix, config.model,
                                           config.source));
    }

    return f1;
  }

 private:
  // AUTOMATED PARAMETER INJECTION HELPER
  // The limits the factory had written in, one function per model, before extrapConfig.json gave them (the functions,
  // without callers, removed on 16 December 2026), kept as a reference for the configuration; "norm" in multiples of
  // the value it starts from. Levy-Tsallis: n [2.1, 30], T [0.01, 10], norm from 1e-6 (absolute) to 1000 (before that,
  // [0.01, 10]). Bose-Einstein, mT and pT exponentials: T [0.01, 10], norm [0.01, 10]. Blast-wave: beta [0.01, 0.99],
  // temp [0.01, 1], n [0.01, 50], norm [0.01, 10].
  static void ConfigureTF1(TF1* f1, const AnalysisStructures::ExtrapConfig& config, double histMaxVal, const std::vector<std::string>& paramNames)
  {
    for (size_t i = 0; i < paramNames.size(); ++i) {
      const std::string& name = paramNames[i];

      // 1. Mass is a fixed physical property, injected directly from the analysis config
      if (name == "mass") {
        f1->FixParameter(i, config.mass);
        f1->SetParName(i, "mass");
        continue;
      }

      // 2. Dynamic shape and normalization parameters are read from the JSON setup. A missing one stops the run, as in
      // DynamicRooFitter: left as it was, it started from ROOT's 0, free and unbounded, and the extrapolation came out
      // of whatever that fit converged to, with one warning.
      const auto found = config.params.find(name);
      if (found == config.params.end())
        throw std::runtime_error(std::format("[FATAL] ExtrapolationModelFactory, '{}': model '{}' needs the parameter '{}', "
                                             "which extrapConfig.json does not set in {}.",
                                             f1->GetName(), config.model, name, config.source));
      const AnalysisStructures::MathParam& param = found->second;

      // Auto-scale ONLY the normalization parameter based on the histogram's maximum value
      double scale = (name == "norm") ? histMaxVal : 1.0;

      double scaledVal = param.val * scale;
      double scaledMin = param.min * scale;
      double scaledMax = param.max * scale;

      f1->SetParName(i, name.c_str());

      // Handle fixed vs free parameters dynamically based on the JSON parsing (isConstant flag)
      if (param.isConstant) {
        f1->FixParameter(i, scaledVal);
      } else {
        f1->SetParameter(i, scaledVal);
        f1->SetParError(i, std::abs(scaledVal) * 0.05 + 0.001);

        // The configuration has min < max (BaseConfigManager::ReadParam stops the run otherwise); the scaled range is
        // unordered only for a "norm" scaled by a spectrum maximum <= 0, which leaves that parameter unbounded. Said by
        // the caller, once per spectrum (CorrelationTaskBase::ExtrapolateSpectrum), not here once per model.
        if (scaledMin < scaledMax) {
          f1->SetParLimits(i, scaledMin, scaledMax);
        }
      }
    }
  }

  // INNER MATHEMATICAL IMPLEMENTATIONS
  static double LevyTsallisFunc(double* x, double* p)
  {
    double pt = x[0], mass = p[0], n = p[1], T = p[2], norm = p[3];
    double mt = std::sqrt(pt * pt + mass * mass);

    double part1 = (n - 1.) * (n - 2.);
    double part2 = n * T * (n * T + mass * (n - 2.));
    double part3 = part1 / part2;
    double part4 = 1. + (mt - mass) / (n * T);
    double part5 = std::pow(part4, -n);

    return pt * norm * part3 * part5;
  }

  static double BoseEinsteinFunc(double* x, double* p)
  {
    double pt = x[0], mass = p[0], T = p[1], norm = p[2];
    double mt = std::sqrt(pt * pt + mass * mass);
    return norm * pt / (std::exp(mt / T) - 1.0);
  }

  static double BlastWaveFunc(double* x, double* p)
  {
    double pt = x[0], mass = p[0], betaMax = p[1], temp = p[2], n = p[3], norm = p[4];

    auto integrand = [&](double r) {
      double beta = betaMax * std::pow(r, n);
      if (beta > 0.999999)
        beta = 0.999999;

      double rho0 = std::atanh(beta);
      double arg00 = pt * std::sinh(rho0) / temp;
      if (arg00 > 700.)
        arg00 = 700.;

      double mt = std::sqrt(mass * mass + pt * pt);
      double arg01 = mt * std::cosh(rho0) / temp;

      return r * mt * TMath::BesselI0(arg00) * TMath::BesselK1(arg01);
    };

    ROOT::Math::Functor1D func(integrand);
    ROOT::Math::Integrator ig(func, ROOT::Math::IntegrationOneDim::kADAPTIVE, 1.e-6, 1.e-6);

    return norm * pt * ig.Integral(0.0, 1.0);
  }

  static double MtExponentialFunc(double* x, double* p)
  {
    double pt = x[0], mass = p[0], T = p[1], norm = p[2];
    double mt = std::sqrt(pt * pt + mass * mass);
    return norm * pt * std::exp(-mt / T);
  }

  static double PtExponentialFunc(double* x, double* p)
  {
    double pt = x[0], T = p[0], norm = p[1];
    return norm * pt * std::exp(-pt / T);
  }
};
