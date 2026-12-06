// Copyright (C) 2026 - zsliu98
// This file is part of ZLEqualizer
//
// ZLEqualizer is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License Version 3 as published by the Free Software Foundation.
//
// ZLEqualizer is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License along with ZLEqualizer. If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include "../../filter_design/filter_design.hpp"
#include "../coeff/bell_power_design.hpp"
#include "../../../chore/smoothed_value.hpp"

namespace zldsp::filter {
    /**
     * an IIR filter which processes audio on the real-time thread
     * @tparam kFilterSize the number of cascading filters
     */
    template <size_t kFilterSize>
    class IIR {
    public:
        IIR() = default;

        virtual ~IIR() = default;

        virtual void reset() = 0;

        virtual void prepare(double sample_rate, size_t num_channels, size_t max_num_samples) = 0;

        void prepareSampleRate(const double sample_rate) {
            sample_rate_ = sample_rate;
            c_freq_.prepare(sample_rate, 0.01);
            c_gain_.prepare(sample_rate, 0.001);
            c_q_.prepare(sample_rate, 0.001);
            c_freq_.setCurrentAndTarget(c_freq_.getTarget());
            updateCoeffs();
        }

        /**
         * update filter parameters
         * @return
         */
        void forceUpdate(const FilterParameters& paras) {
            c_filter_type_ = paras.filter_type;
            c_order_ = paras.order;
            c_freq_.setCurrentAndTarget(paras.freq);
            c_gain_.setCurrentAndTarget(paras.gain);
            c_q_.setCurrentAndTarget(paras.q);
            updateCoeffs();
        }

        void restoreParameters(const FilterParameters& paras) {
            if (paras.filter_type != c_filter_type_ || paras.order != c_order_)
                reset();
            forceUpdate(paras);
        }

        /**
         * update filter parameters
         * @return
         */
        void updateParas(const FilterParameters& paras) {
            if (paras.filter_type != c_filter_type_ || paras.order != c_order_) {
                c_filter_type_ = paras.filter_type;
                c_order_ = paras.order;
                updateCoeffs();
                reset();
            }
            c_freq_.setTarget(paras.freq);
            c_gain_.setTarget(paras.gain);
            c_q_.setTarget(paras.q);
        }

        /**
         * set the frequency of the filter
         * @param freq
         */
        template <bool force = false>
        void setFreq(const double freq) {
            if constexpr (force) {
                c_freq_.setCurrentAndTarget(freq);
            } else {
                c_freq_.setTarget(freq);
            }
        }

        [[nodiscard]] double getFreq() const {
            return c_freq_.getTarget();
        }

        /**
         * set the gain of the filter
         * @param gain
         */
        template <bool force = false>
        void setGain(const double gain) {
            if constexpr (force) {
                c_gain_.setCurrentAndTarget(gain);
            } else {
                c_gain_.setTarget(gain);
            }
        }

        [[nodiscard]] double getGain() const {
            return c_gain_.getTarget();
        }

        /**
         * set the Q value of the filter
         * @param q
         */
        template <bool force = false>
        void setQ(const double q) {
            if constexpr (force) {
                c_q_.setCurrentAndTarget(q);
            } else {
                c_q_.setTarget(q);
            }
        }

        [[nodiscard]] double getQ() const {
            return c_q_.getTarget();
        }

        [[nodiscard]] bool isFreqQSmoothing() const {
            return this->c_freq_.isSmoothing() || this->c_q_.isSmoothing();
        }

        void skipSmooth() {
            c_freq_.setCurrentAndTarget(c_freq_.getTarget());
            c_gain_.setCurrentAndTarget(c_gain_.getTarget());
            c_q_.setCurrentAndTarget(c_q_.getTarget());
        }

        /**
         * set the type of the filter, the filter will always reset
         * @param filter_type
         */
        void setFilterType(const FilterType filter_type) {
            c_filter_type_ = filter_type;
        }

        [[nodiscard]] FilterType getFilterType() const {
            return c_filter_type_;
        }

        /**
         * set the order of the filter, the filter will always reset
         * @param order
         */
        void setOrder(const size_t order) {
            c_order_ = order;
        }

        [[nodiscard]] size_t getOrder() const {
            return c_order_;
        }

        /**
         * update filter coefficients
         */
        virtual void updateCoeffs() = 0;

        [[nodiscard]] size_t getFilterNum() const {
            return current_filter_num_;
        }

        std::array<std::array<double, 5>, kFilterSize>& getCoeff() {
            return coeffs_;
        }

    protected:
        template<class Coeff>
        void updateCurrentIirCoefficients() {
            const double frequency = c_freq_.getCurrent();
            const double quality = c_q_.getCurrent();
            const double gain = c_gain_.getCurrent();
            if ((c_filter_type_ == kPeak || c_filter_type_ == kLowShelf || c_filter_type_ == kHighShelf)
                && c_order_ == 2) {
                // Gain automation reuses the band geometry without disturbing
                // the target-frequency cache used by the dynamics detector.
                if (c_filter_type_ != geometryType_ || frequency != geometryFrequency_
                    || quality != geometryQuality_ || sample_rate_ != geometryRate_) {
                    FilterDesign::updateCache<Coeff>(c_filter_type_, c_order_, frequency, sample_rate_,
                                                     quality, geometry_.data());
                    geometryType_ = c_filter_type_;
                    geometryFrequency_ = frequency;
                    geometryQuality_ = quality;
                    geometryRate_ = sample_rate_;
                }
                FilterDesign::updateGainLinear<Coeff>(c_filter_type_, c_order_, std::exp2(gain * kDbToExp2Sqrt),
                                                      geometry_.data(), coeffs_);
                current_filter_num_ = 1;
                return;
            }
            current_filter_num_ = FilterDesign::updateCoeffs<Coeff>(
                c_filter_type_, c_order_, frequency, sample_rate_, gain, quality, coeffs_);
        }

        std::array<std::array<double, 5>, kFilterSize> coeffs_{};
        size_t current_filter_num_{1};
        zldsp::chore::SmoothedValue<double, zldsp::chore::kLin> c_gain_{0.0};
        zldsp::chore::SmoothedValue<double, zldsp::chore::kMul> c_q_{0.707};
        zldsp::chore::SmoothedValue<double, zldsp::chore::kFixMul> c_freq_{1000.0};
        size_t c_order_{2};
        FilterType c_filter_type_{FilterType::kPeak};
        std::array<double, std::max(kFilterSize * 3 + 1, BellPowerCache{}.size())> cache_{};

        double sample_rate_{48000.0};

    private:
        BellPowerCache geometry_{};
        FilterType geometryType_{kPeak};
        double geometryFrequency_{-1.0}, geometryQuality_{}, geometryRate_{};
    };
}
