# ADI-Q validation

This is a Windows x64 development build. These checks do not establish complete sonic equivalence, full host certification or a guarantee that every callback meets a real-time deadline.

## Current usability build: 0.3.17

New peerless checks exercise mouse-down/up Undo/Redo and Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z against changed frequency/gain/Q drafts, both singly and in a grouped selection. Only the pre-existing sentinel action may write; the draft must close without parameter touches, preserve the opposite history branch, and remain inert under later Return, blur, Tab or history callbacks. Header checks cover both focus flags on every action button. Relocated-card frequency/Q tests cover hit targets, entry bounds, field-only balanced gestures and exact Undo/Redo at normal and minimum sizes. These checks do not create a native peer or establish native focus routing, host input delivery or live acceptance; those remain for the external tester. The generated package test report records the executed result.

New peerless tests cover visible focus-perimeter drawing/removal on all card value fields, preferred-side placement at positive/negative 7.3 and 11 dB across three editor sizes and frequency edges, and preserved four-row height/opposite-node clearance. History tests stage a grouped draft with an existing redo branch, cancel it, invoke Redo during a second draft, and verify that the old draft cannot later write. Stationary held audition preserves available Undo/Redo. These checks do not launch native windows, capture the desktop, simulate desktop input or replace hosted validation. At the normal 1100x700 editor size, the +7.3 dB card stays above its node; more constrained edges use a lateral fallback instead of covering the opposite vertical corridor.

New self-contained checks cover the card's neutral focus policy and Return after every field's commit, Escape, rejection, restore, blur and Tab closure. Card action buttons do not accept keyboard focus, while frequency/gain/Q fields remain editable from the keyboard. These peerless routing checks cannot prove native key delivery or establish that the hosted Enter-to-bypass defect is resolved; that acceptance belongs to the external tester.

Parameter-history checks cover first-actual-write host touches, allowed-only and duplicate parameters, unchanged physical-value round trips, external value changes while an editor is idle, grouped first-write undo snapshots and return-to-origin edits. Empty text edits, unchanged/rejected commits and stationary Solo holds are expected to generate zero parameter touches and writes. Horizontal-only node movement touches frequency; vertical movement legitimately touches Gain and absolute Target Gain because both values change. Unused Q/order/slope/dynamics axes remain silent. Restore during the first or a nested begin callback invalidates the interrupted write, closes only begun touches and prevents stale pending callbacks. The retained undo grouping and restore/editor-close cleanup are unchanged. The package's generated self-test and CTest reports are the authority for execution results; host Touch/Latch automation behavior is not established by these checks.

Retained checks cover repeated text rejection, correction with one undo, grouped selection, state restore and editor teardown. Four-row layout checks keep note/cents separate, hide gain on gainless filters and retain the cut slope shortcut. Deterministic opacity checks plus a peerless timer test cover the added three-second hold, fade and direct reentry handling, not the observed native reentry delay. Card wheel idle remains 500 ms; its field sensitivities are unchanged. Audio processing, display-range easing, scaling, captured-input scheduling and the frame-readiness gate are unchanged from the accepted build. This revision includes no new live capture or host-latency measurement.

External round-14 testing of 0.3.14 confirmed the compact-card/hold behavior, wheel undo boundary, reopen focus and short timing regression, while exposing the Enter-to-bypass defect addressed here. It also confirmed deferred differences: uneven reference card-wheel acceleration versus ADI-Q's fixed steps, especially for Q; the always-bell shape icon; fade cadence and delayed hover reentry; and the dynamic endpoint policy. Reference gain edits preserve relative dynamic range, whereas ADI-Q card/panel gain edits retain an absolute target and only node dragging translates that target. These are known differences, not unmeasured assumptions, and are not changed in 0.3.15. Prior live acceptance does not substitute for the new build's keyboard/host-touch retest.

Startup-policy tests cover peerless renderer-log silence and one-shot focus conditions. Direct key routing in a reopened offscreen editor exercises Undo/Redo, but does not prove native host focus delivery. That specific check is delegated to the external tester.

New self-contained checks cover invalid numeric text from nonzero Output, Gain Scale and Lookahead values without host writes or undo entries; valid unit entry and host percent formatting; compact card text with exact no-op Enter/blur/Tab; wheel-burst undo/redo and field/idle/node/state/editor-close boundaries; and close-during-card-drag followed by the first new node gesture. Windows stale-input recovery is also checked through a deterministic policy model, not native input injection. These checks cannot establish the hosted first-press repair or visible latency: those remain for the external tester.

Retained checks cover card containment, hover-to-edit, field-only wheel routing, calibrated field gain sensitivity, numeric select-all editing, percentage units, analyzer mode/state/preset migration and unchanged prior parameter indices. The package's generated self-test and CTest reports give the executed results. This revision does not include a live capture or a measured host-latency result.

Normalized cached paths are compared against the prior expanded-coordinate raster geometry across continuous display ranges. An offscreen software-paint check reports steady, first-scale and animated paint durations without creating a native peer. These times are not Direct2D, vblank, presentation or host measurements. Frequency-grid generation, per-paint path building and label shaping have been removed from unchanged/rescale-only work. The external tester corrected the earlier first-excursion gap report: its node-displacement threshold missed small easing-tail movements, while screen content updated every 17–20 ms. This revision leaves those caches and range/presentation timing unchanged. The retained diagnostic hooks subdivide graph paint into axes, spectrum and responses.

Second-order shelf design curves map displayed Q logarithmically from 0.025–40 onto analog pole Q 0.125–4. At displayed Q=1 this is the monotonic neutral value 1/sqrt(2). Independent polynomial checks cover high/low shelves, boosts/cuts, quality endpoints and sample-rate-independent design curves. Bell/cut models and every audio coefficient generator remain unchanged. The plotted design is not an exact audible digital response near Nyquist.

The Release self-contained suite passed with the revised card, range, keyboard and MIDI checks. Passing component checks do not establish hosted visual acceptance: hands-on feedback exposed gaps in the earlier placement and stepped, gesture-local range contracts. The current package's test report is the authority for its exact build/test result. No new hosted mouse/visual latency measurement is implied.

The new self-contained checks cover exact musical-note conversion, continuous main-frequency storage, five-significant-digit display, frequency UI bounds, state/preset round-trips, editable information-card text/drag controls, grouped undo and host gestures, invalid-text focus loss, stale edits after restore, and audition release on mouse-up/editor close. The display uses analytical design curves, separately from the retained digital-response oracle tests. No audio processing algorithm was replaced to make the graph look different.

The revised range checks cover symmetric continuous expansion from 12 toward 30 dB, small excursions using intermediate scales, transient recovery, contraction without an active gesture, invalid-input safety and refresh-rate-independent easing at 30/60/120/144 Hz. Expansion/contraction time constants of 80/180 ms implement the requested reactive behavior; they are not extracted reference animation values. Original dB-per-pixel drag sensitivity is retained during scale animation. The target derives from enabled-band extents rather than a gesture-local stack, so releasing or clicking elsewhere cannot latch an otherwise unnecessary 30 dB scale. A large enabled band still legitimately requires an expanded view.

New component checks cover compact sign-aware card placement, graph/rack/footer containment, musical keyboard coordinates and selected-band frequency edits, plus MIDI CC learning, mapping lifetime and state. Band and global advanced controls stay in the reserved lower rack; mode changes and selection do not resize the graph. The keyboard is a frequency editor rather than a synthesizer or MIDI-note sender. MIDI learning is limited to the four exposed target choices and absolute any-channel CC values; complete reference MIDI workflow behavior is not claimed.

Live verification is delegated to the external UI tester: upper-edge curve/label geometry at 44.1/48 kHz, card positioning above boosts/below cuts and edge behavior, note/cents entry, non-obstructing controls, a video of reactive gain expansion/return, frequency/gain grid appearance, piano interaction and actual host MIDI routing. A short horizontal/vertical latency plus Shift/mode-undo regression is also required. Display margins, easing constants, card-field sensitivity and minor-grid styling are not claimed as measured reference constants. No new live capture or timing result is implied by deterministic component tests.

The ordinary second-order bell design uses bandwidth-normalized Q with a standard analog quality factor of Q/sqrt(2). Its +6 dB, 30 kHz, Q=1 target is 4.410712 dB at 20 kHz, 4.962260 dB at 22 kHz, 6 dB at 30 kHz and 5.086048 dB at 40 kHz, independent of processing sample rate. These are independently reproducible mathematical checks, not audio-output measurements above Nyquist. Other shapes/slopes retain the included analytical design conventions; full visual equivalence is not established.

The following timing implementation is retained unchanged from the accepted normal build:

This build promotes captured-input waiting/dispatch and Shift output level scaling into the normal configuration, without detailed timing logging. It also checks the existing one-frame swap-chain readiness event before rendering; unavailable frames retain dirty regions and retry on a later vblank without blocking the message thread. Self-contained gate tests cover first-frame readiness, backlog deferral, failed presentation retry, same-chain permit retention, missing/failed wait handles and swap-chain recreation. These deterministic tests are not a measurement of display scanout.

The preceding live round measured horizontal node lag at approximately 21.3 ms in both the lab and a host, with 1050/1050 and 180/181 moving-frame drain hits respectively. Shift notches agreed with the reference within 0.0011 dB in 66 tested cases. Vertical drags occasionally retained an extra presentation frame (2 of 8 runs); parameter and paint tail latencies also exceeded median targets. Those measurements precede the new readiness gate and do not validate its effect.

Acceptance requires frame-matched capture on this normal build: at least 10 vertical and 5 horizontal drags in both the lab and a host, visible latency and presentation-to-visible vblank counts, drain-hit observations where available, and a short Shift regression. Watch specifically for new recurring 33 ms gaps from readiness deferral. Scaling, coarse drag sensitivity and band-card caching remain outside this change.

Audio-processing checks cover all dynamics/spectral flag combinations at 44.1/48/96 kHz in float and double. Spectral-only and both-on share impulse-measured/reported latency: 1024/2048/4096 samples at low/medium/high resolution for 44.1/48 kHz, doubled at 96 kHz. Both-on attenuation responds to signal level; spectral-only retains static filtering. No new audio or CPU matching study is claimed.

The following sections retain historical validation scope; their version-specific limitations are not a replacement for the current summary.

## Calibrated gesture revision

### 0.3.1 usability follow-up

Self-contained checks cover timed Q wheel increments, mixed gain/cut drag gating, exclusive ordinary/spectral mode switching with undo, bottom-docked details, and directly accessible output polarity/auto gain. The gain plotting half-span is now floor(0.4 * plot height), reserving the lower area for controls; ticks span the entire selected range in quarter-range steps. This layout is a design adjustment informed by screenshots, not a measured pixel-identical native layout. Notes use A4=440 Hz, scientific octave numbering (MIDI 60=C4), and nearest-semitone cents.

Q wheel uses Windows JUCE delta-to-detent conversion, bounded event intervals and twice the resulting velocity in normalized Q space. The first event uses 500 ms. Fine mode scales by 0.1; bell direction uses gain/target/cursor-side context. Other wheel paths (gain, dynamic range and fractional slope) retain their prior sensitivity and need further calibration; trackpad and non-Windows adaptation are not certified. Mixed gain/gainless ordinary drag suppresses gainless vertical edits; mixed cut/non-cut wheel selections suppress cut edits. These bounded rules do not establish every mixed routing/modifier combination.

Static and endpoint curves are cached per band and invalidated by their filter parameters, graph span, processing model and sample rate. Dynamic current-gain display still updates. Shading shows configured response endpoints, not a claim that every instantaneous spectral bin reaches its endpoint. The digital response oracle remains the engine's own coefficients; no DSP edge-response matching change is included.

Native window capture timed out on the isolated reference host, including the documented recovery attempt. No further native GUI input was issued. Live mouse positioning, menu placement and 4K/mixed-DPI behavior remain unverified. Component snapshots and transformed-coordinate tests are not substitutes for that host verification.

Version 0.3.0 changes graph interaction, main-band Q range/precision and the fractional-cut Q input ceiling. It does not replace the signal-processing algorithms or the preset/state format. Main Q is continuous over 0.025–40 with normalized law `40^(2*n - 1)`. Existing physical saved values retain their meaning; host-normalized Q automation is intentionally reinterpreted. This is a user-approved development compatibility break, not a transparent automation migration. There is no new sound-match or CPU-parity claim.

Ordinary nongain Q uses normalized displacement divided by twice the floored half-height of the graph, independent of gain-display range. Band-pass reverses its vertical direction; notch does not. Cut/all-pass Q requires slope above 6 and at most 96 dB/oct. Cut node height represents `60*n - 30` dB when Q is enabled; shelves use half their gain, and notch/band-pass/all-pass stay on the baseline. Ctrl-drag keeps frequency movement and uses 0.005 normalized Q per logical pixel for gain shapes, with the selected anchor's gain sign reversing bell direction. Ctrl-Q consumes incremental displacement, including when clamped; ordinary Q remains start-relative. Shift scales movement by 0.1. Alt locks according to maximum travel while held and restores the unconstrained axes when released. Gain groups use the selected maximum effective gain, not merely the anchor's magnitude.

Independent inspection was conducted outside the distributable source tree. Parameter maps were checked with 1001-point normalized sweeps and 257 randomized inverse holdouts. Direct calls into an isolated native Q helper covered 3,300 shape/sign/displacement cases with exact float32 agreement. Another 560 native geometry-chain cases verified the height law, including odd heights and multiple display ranges, with maximum normalized error `1.24e-7`. Live object inspection resolved shape indices and slope gates. These measurements support the scalar mappings implemented here; they are not a complete end-to-end mouse-event or pixel comparison. No proprietary code, binary fixture or external-plugin loader is required by the public implementation/tests.

Modifier rebasing, return-to-origin, clamp reversal and wheel edits during held drags have self-contained regression tests. Shift/mode changes consume the current event's vertical displacement; Shift also rebases frequency, while a gain/Q mode change alone retains the frequency anchor. Tests cover three editor sizes, grouped edits, balanced host gestures, single-action undo/redo, continuous low-Q changes and physical state/preset round-trips through Q=40. Extreme cut-Q nodes can leave a narrow display range; their unbounded location is retained rather than inventing edge pinning. The 0.3.1 Q-wheel and mixed-selection changes are scoped above; every mixed-shape/channel interaction, zoom/device-pixel conversion and full hosted interaction parity remain uncertified.

The response grid evaluates unique frequencies only through Nyquist (22.05 kHz at 44.1 kHz, 24 kHz at 48 kHz), while retaining the 10 Hz-30 kHz editing axis. Curves and their fills end at the correct horizontal coordinate rather than repeating a clamped endpoint. Ordinary Minimum Phase/SVF display uses the existing digital coefficient equations. Corrected static modes retain their analytical target; fractional/spectral bands retain their own response models. Finite-FIR ripple and arbitrary multiband parallel/stereo transfer are not fully simulated by this display.

Context-menu options retain the originating component for scale inheritance but anchor to the event's converted global position, not the full graph rectangle. Test fixtures include 45 transformed/window-offset anchors, nested event retargeting, submenu inheritance and editor lifetime guards. These coordinate fixtures do not certify behavior in an actual host at 4K or mixed monitor DPI.

The digital display oracle includes Q=40 alongside its previous ordinary and edge-response fixtures at 44.1/48/96 kHz. Corrected and parallel single-band oracles remain included. Fractional-cut analytical cutoff/resonant-pair and finite/stable edge tests also include Q=40. Deterministic component snapshots cover bells, shelves, cuts and notches at all three rates. These rendered component images are not hosted/native-DPI screenshots. The accompanying self-test report records the executed results for this build.

The earlier 0.2.3 inspection loaded an isolated reference editor, but window capture failed twice before any mouse inputs. This revision obtains scalar evidence by native method/parameter inspection instead of claiming that capture succeeded. A real hosted high-DPI visual comparison is still outstanding, so complete one-to-one mouse feel is not claimed.

## Historical 0.2.2 audio validation

The audio results below belong to the 0.2.2 engine and its explicitly identified module. They were not rerun as a new performance study for 0.3.0, and do not certify the newly exposed Q=25–40 region. The current build reruns the self-contained suite, including its added UI and extended-Q regressions.

## Self-contained checks

`ADIQTests` builds with the product and uses generated signals, analytical expectations and local state/editor operations. It does not load an external plugin. The suite covers:

- Float/double, mono/stereo, zero/odd/oversized callbacks, 44.1/48/96 kHz, partitions including 128–4096 samples, re-preparation and all six inherited processing structures.
- Static/dynamic equalization, detector routing, internal/external keys, bypass, latency, audition and spectral/fractional integration.
- Spectral reconstruction and partition invariance; independent complex-biquad and Hann-bin endpoint expectations; signed bell/shelf targets; near-zero and extreme ranges; geometry/range/resolution cache invalidation; coalesced updates and spread-reuse equivalence.
- Fractional cuts, analytical power anchors, minimum-phase numerators, stable rejection/fallback, direct/SVF equivalence and extreme-rate finite output.
- State/preset validation, undo/redo, A/B, editor gestures and resizing.

The spectral magnitude oracle checks 871,920 bins across four rates through 384 kHz, all three shapes, Q 0.025–40 and gains through ±90 dB, including 10/30/100 Hz, DC, Nyquist and near-center probes. Maximum scalar/vector difference was `1.52588e-5 dB`; maximum difference against independent complex-transfer equations was `1.33612e-5 dB`. Stable real/imaginary squared norms avoid the severe near-DC cancellation of expanded cosine power polynomials. The power floor does not clip the valid extreme-gain fixtures. A separate detector power-to-dB oracle measured a maximum difference of `3.05176e-5 dB` from scalar conversion. These are numerical-math checks, not overall sound-match tolerances.

Dynamic spectral weights now use the raw analytical target-minus-base response, normalized by range. Legacy static clipping remains; only unclipped base curves reach the unshifted analytical target. Partial activity interpolates the endpoint difference in dB. Tiny ranges below `1e-6 dB` have zero dynamic weight. Detector thresholds, background windows, spreading and envelope timing remain the same. Cached base curves and frame-dirty coalescing avoid work for overwritten, unconsumed curve updates; they do not drop a rendered frame. Detector SIMD conversion retains the original float powers, double prefix accumulation, background means, peak neighborhood and floor. See `SPECTRAL_DESIGN.md`.

## Cut and ordinary-dynamics equivalence

Second-order transposed-direct-form low-pass automation batches the same analytical equations without reducing their update rate. Every smoothed frequency/Q value is retained. Rejected designs use the scalar generator and its guarded fallbacks. Once all smoothing ends, remaining samples use the fixed coefficients. Other orders and structures retain their existing paths.

The cut batch oracle spans 44.1/48/96/192/384 kHz, Q 0.025–40, logarithmic frequency sweeps, odd/empty batches and protected output tails. Maximum normalized coefficient difference from the current scalar generator was zero. Float/double audio fixtures with one/two/three channels, zero/odd/large callbacks, smoothing, bypass and re-entry also measured zero residual. Shape/order switching is checked with both preserved and reset filter history. These finite fixtures do not prove universal bit identity.

The existing 15,360-case fast-versus-pivoted power-fit test still agrees on fallback decisions. Maximum coefficient difference was `4.0022e-10`, normalized complex-response difference `2.01133e-6`, and rendered sample difference `8.30951e-12`. The new bounded monotonic Hermite fallback has 3,407 accepted and 913 safely rejected analytical test cases. It preserves DC curvature and checks anchors, monotonicity, minimum phase, stability and direct/SVF equivalence. It intentionally changes some formerly rejected low-pass designs; it is not a universal phase improvement. Existing accepted designs, first-order cuts and high-pass design rules are unchanged.

Ordinary-bell optimization retains per-sample detection, envelopes and coefficients. The gain oracle measured relative error `6.24681e-16` for double and zero for float. Bell batching measured normalized coefficient error `3.91587e-16` and maximum absolute rendered difference `2.41154e-13`. Dispatch transitions measured at most `3.60822e-16`. These are implementation-equivalence results against our own scalar equations, not another product's detector law.

## Timing methodology

Measurements time `processBlock` only with the editor closed. Loading, preparation, generation, export, parameter setters and automation-event submission are outside timed callbacks. Internal smoothing, coefficient generation and processing are included. Runs are sequential and unpaced, not driven by an audio device. OS preemption remains in the records. A callback longer than `bufferSize / sampleRate` is a measured budget exceedance, not an observed DAW dropout.

The machine is an Intel Core i7-4930K on Windows 10 IoT Enterprise LTSC with the Balanced power plan. The build uses static SSE2 and does not require AVX2 or hardware FMA. These results do not predict every CPU, host, power state or competing workload.

Paired automation tests compare frozen 0.2.1 and 0.2.2 modules, with identical generated input/control bytes and applied events, deterministically shuffled workloads and alternating pair order. Each capture renders three seconds, excluding the first half second from warmed timing. Six ordinary 12 dB/oct low-pass workloads cover 6/24 bands, 48/96 kHz, 128/2048 samples, rapid writes every two callbacks, slower writes every 4096 samples, and one asymmetric-input case. Cutoffs span 200 Hz–12 kHz and Q 0.5–2. Three paired repeats per workload produce 36 captures. A separate three-pair stress automates 24 spectral ranges at 96 kHz / 128 samples. Its frame-callback statistics are inferred from the known 1024-sample hop/reset schedule, not internal instrumentation; all callbacks and outliers remain included.

The steady matrix covers 44.1/48/96 kHz × 128/256/512/1024/2048/4096 samples × static/ordinary dynamic/Medium spectral × 1/8/24 bands: 162 workloads. It uses deterministic stereo-identical noise, centers spanning 80 Hz–16 kHz, Q 1, and ordinary timing controls at 10 ms attack / 100 ms release. Spectral detector settings are shared across bands and benefit from exact spread reuse. The all-distinct-key case is not characterized by this matrix.

## Measured results

The following historical audio/timing results use the 0.2.2 module SHA-256 `4c8a5c89c3d1444581a8784d4f5551250d83192fa66c307794c14fa90b0f65c4`, not the new UI revision or an intermediate candidate.

### Ordinary-cut automation

Across 36 captures (18 pairs), the median of six workload median paired mean-time reductions versus 0.2.1 was **72.087%**, ranging from 62.688% to 89.954%. This is not aggregate system CPU. Candidate cuts exceeded their callback budget once in 25,659 warmed callbacks; the baseline exceeded it 289 times. The retained candidate outlier was 1339.6 microseconds against a 1333.3-microsecond budget.

| Workload | Baseline median mean, us | Candidate median mean, us | Candidate median p95, us | Paired mean-time reduction |
| --- | ---: | ---: | ---: | ---: |
| 96 kHz / 128 / 6 bands, rapid | 132.049 | 36.814 | 67.0 | 69.767% |
| 96 kHz / 128 / 24 bands, rapid | 474.109 | 132.815 | 250.6 | 72.416% |
| 48 kHz / 128 / 24 bands, rapid | 495.753 | 132.751 | 346.5 | 73.427% |
| 96 kHz / 2048 / 24 bands, 4096-sample writes | 7479.197 | 708.666 | 1112.3 | 89.954% |
| 96 kHz / 128 / 24 bands, 4096-sample writes | 126.339 | 47.139 | 222.8 | 62.688% |
| 96 kHz / 128 / 24 bands, asymmetric input | 483.136 | 143.416 | 313.5 | 71.759% |

Ratios are medians of paired ratios, not ratios of the displayed medians. Five 96 kHz workloads were completely float32 bit-identical to 0.2.1, covering 10,091,520 exported samples. The 48 kHz workload intentionally changes where the Hermite fallback activates: maximum per-file residual RMS `0.000210635`, peak `0.00503040` in absolute linear amplitude. No fitted gain or alignment was used. Separate current-scalar equivalence tests isolate the SIMD refactor from that filter-design change.

Four ordinary-bell regression renders were finite and bit-identical to 0.2.1 across 2,691,840 exported float32 samples, with no measured budget exceedances. This small smoke set is not a new external-product CPU-parity study.

### Spectral-range automation limitation

The three-pair 24-band range-automation test at 96 kHz / 128 samples has a **45.275% higher median paired mean time** than 0.2.1. The candidate median mean/p95 was 149.103/1067.5 microseconds versus 100.443/679.6 for the baseline. Candidate exceedances were **22 / 5,625**, versus 2 for the baseline; its worst callback was 3050.3 microseconds. The new analytical endpoint sweeps still have a measurable cost despite curve caching, coalescing and SIMD.

Schedule-derived frame callbacks had means of 1060.10–1150.29 microseconds. Their three p95 values were 1083.2, 1095.3 and 1628.5 microseconds against a 1333.3-microsecond callback budget; 22 of 705 frame callbacks exceeded it. Between-frame callbacks had no exceedances. Thus lower average load must not be mistaken for an absence of frame bursts. No latency padding or frame decimation is used to conceal this limitation.

### Steady workload matrix

All 162 workloads produced finite output. Across 64,971 warmed callbacks there was one exceedance: 96 kHz / 128 samples / 24 spectral bands, at 1385.6 microseconds (103.92% of its budget). The largest per-workload mean and p95 budget fractions were 11.7253% and 43.59%. These are single-run observations, not a zero-dropout guarantee.

Selected 24-band results, in microseconds per warmed callback:

| Rate / buffer / mode | Mean | p95 | Maximum | Nominal budget |
| --- | ---: | ---: | ---: | ---: |
| 44.1 kHz / 128 / dynamic | 149.410 | 156.6 | 205.1 | 2902.5 |
| 48 kHz / 128 / dynamic | 157.584 | 254.5 | 405.0 | 2666.7 |
| 96 kHz / 128 / dynamic | 156.337 | 201.5 | 373.2 | 1333.3 |
| 96 kHz / 4096 / dynamic | 4623.184 | 4680.2 | 5014.8 | 42666.7 |
| 96 kHz / 128 / spectral | 82.533 | 581.2 | 1385.6 | 1333.3 |
| 96 kHz / 4096 / spectral | 2367.400 | 3524.2 | 3556.7 | 42666.7 |

### Response tradeoffs

A separate 261-case local generated-signal comparison was finite throughout. It includes 164 cut cases and 97 spectral cases, with six reserved holdouts disclosed only after response-model freeze. It is not part of the self-contained unit suite and establishes no general sound match.

One diagnosed low-pass case improved maximum magnitude/phase error from 0.914675 dB / 4.487106 degrees to 0.184452 dB / 0.861284 degrees. One independent holdout regressed from 0.604341 dB / 3.267192 degrees to 0.792298 dB / 3.293270 degrees; the other 162 cut maxima were unchanged within 0.0001 dB / 0.001 degrees. The fallback is retained as a bounded development tradeoff, not a universally more accurate replacement.

Spectral case-maximum magnitude errors improved in 10 cases, regressed in 62 and were unchanged in 25 within 0.0001 dB. The largest increase was 0.15194 dB. An individual fully triggered off-center probe improved from about 0.475 dB to 0.019 dB error, but the surrounding detector edge worsened. A manual-width diagnostic still has about 9.95 dB error. These results support the analytical endpoint correction, not a claim that the remaining detector-mask mismatch is fixed or that every setting improves.

No fresh external-product timing comparison was run for this revision. Historical timing ratios are not substituted for the current own-build paired results.

## Reproducibility and remaining scope

Packaged source, module, test executable and test report are bound by SHA-256 inventories in each release's build verification and manifest. The source package includes pinned dependency sources and license notices. Private exploratory tooling and captures are not distributed as plugin source. Historical Windows file-resource and VST3 metadata versions are 0.2.2; the current UI package uses 0.2.3 for both.

Spectral high-Q/quantized plateaus, manual-threshold width, dense/noisy material and transient behavior retain differences. Shallow/first-order cuts, high-pass and some upper-spectrum phase responses also retain limitations. No universal CPU parity, sample-accurate host automation or perfect sound match is established. GUI-open operation, other FIR structures, all-distinct spectral detector settings, arbitrary routing, multi-instance sessions, music listening and live audio-device scheduling are outside this timing validation. See `FEATURE_STATUS.md` and `SPECTRAL_DESIGN.md`.
