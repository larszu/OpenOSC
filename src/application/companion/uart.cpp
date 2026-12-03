#include "openosc/companion/uart.hpp"
#if defined(__arm__)
#include "openosc/companion/uart_samples.hpp"
#include "openosc/platform/board.hpp"
#include "openosc/platform/interrupts.hpp"
#include "openosc/settings/json_workspace.hpp"
#include "stm32h7xx_hal.h"
#include <algorithm>
#include <new>

namespace openosc::companion {
namespace {
// Keep PA14's reset low level for ESP deep sleep. PA13 receives ordinary UART polarity.
constexpr uint32_t Tx = GPIO_PIN_14, Rx = GPIO_PIN_13;
constexpr uint32_t TxReset = Tx << 16;
constexpr uint8_t TxBit = uint8_t(Tx >> 8); // PA14 in the high byte of ODR.
// The scratch (SRAM4, BDMA2): the reply decoder, then storage shared by TX bits and the RX ring.
// The ring only starts writing after the TX completion interrupt. Keep the decoder outside both
// regions so it can be initialized before either DMA starts.
constexpr size_t Scratch = JsonWorkspace::TextCapacity;
constexpr size_t DecoderBytes = (sizeof(UartSamples) + 31) & ~size_t(31);
constexpr uint32_t RingSamples = 2048, RingMask = RingSamples - 1; // Its halves: interrupts.
constexpr size_t TransferBytes = Scratch - DecoderBytes;
static_assert(TransferBytes >= RingSamples + Wire::Bytes * CharacterBits);
// The reply's window after the last bit sent: the module's answer and a slow loop pass of it.
constexpr unsigned ReplyWindowUs = 4800;
constexpr uint32_t TxEvent = HAL_DMAMUX2_REQ_GEN_LPTIM2_OUT | HAL_DMAMUX_REQ_GEN_RISING | DMAMUX_RGxCR_GE;
constexpr uint32_t RxEvent = HAL_DMAMUX2_REQ_GEN_LPTIM3_OUT | HAL_DMAMUX_REQ_GEN_RISING | DMAMUX_RGxCR_GE;
constexpr uint32_t RxFlags = BDMA_IFCR_CTEIF2 | BDMA_IFCR_CTCIF2 | BDMA_IFCR_CHTIF2;
constexpr uint32_t TxFlags = BDMA_IFCR_CTEIF1 | BDMA_IFCR_CTCIF1 | BDMA_IFCR_CHTIF1;

void resetTimers() {
    // ES0478 §2.12.1: reset LPTIM through RCC when disabling it.
    constexpr uint32_t Timers = RCC_APB4RSTR_LPTIM2RST | RCC_APB4RSTR_LPTIM3RST;
    SET_BIT(RCC->APB4RSTR, Timers);
    CLEAR_BIT(RCC->APB4RSTR, Timers);
}

bool prepare(LPTIM_TypeDef &timer, uint32_t ticks) {
    timer.CR = LPTIM_CR_ENABLE;
    timer.ARR = ticks - 1;
    timer.CMP = ticks / 2;
    constexpr uint32_t Ready = LPTIM_ISR_ARROK | LPTIM_ISR_CMPOK;
    const uint32_t begin = DWT->CYCCNT;
    while ((timer.ISR & Ready) != Ready)
        if (uint32_t(DWT->CYCCNT - begin) >= SystemCoreClock / 40000u) return false;
    return true;
}
// The byte the DMA writes to ODR's high byte rewrites PA8..PA15 at once: only PA14 may be a GPIO
// output among them (the others are alternate functions or inputs, which ignore ODR).
bool highByteIsOurs() {
    const uint32_t moder = GPIOA->MODER >> 16;
    for (unsigned pin = 0; pin < 8; ++pin)
        if (pin != 6 && ((moder >> (2 * pin)) & 3U) == 1U) return false;
    return true;
}
// CKPER's rate when it runs from HSI (BatteryMonitor selects that for the ADC): 64 MHz / HSIDIV.
uint32_t clkpFrequency() {
    if (__HAL_RCC_GET_CLKP_SOURCE() != RCC_CLKPSOURCE_HSI || !(RCC->CR & RCC_CR_HSIRDY)) return 0;
    return HSI_VALUE >> (__HAL_RCC_GET_HSI_DIVIDER() >> RCC_CR_HSIDIV_Pos);
}
UartSamples &decoder(char *scratch) { return *std::launder(reinterpret_cast<UartSamples *>(scratch)); }
const uint8_t *ring(char *scratch) { return reinterpret_cast<const uint8_t *>(scratch + DecoderBytes); }
}

bool Uart::probeOwnsClock() const { return GPIOA->IDR & Tx; }
bool Uart::debugAllowed() { return (FLASH->OPTSR_CUR & FLASH_OPTSR_RDP) == OB_RDP_LEVEL_0; }

bool Uart::open() {
    if (owner_ == this) return true;
    if (owner_ || (CoreDebug->DHCSR & CoreDebug_DHCSR_C_DEBUGEN_Msk)) return false;
    __HAL_RCC_GPIOA_CLK_ENABLE();
    if (probeOwnsClock()) return false;
    pll3Hz_ = 0;
    if (__HAL_RCC_GET_FLAG(RCC_FLAG_PLL3RDY)) {
        PLL3_ClocksTypeDef pll3{};
        HAL_RCCEx_GetPLL3ClockFreq(&pll3);
        pll3Hz_ = pll3.PLL3_R_Frequency;
    }
    clkpHz_ = clkpFrequency();
    baud_ = 0;
    applied_ = UartClock::Source::None;
    if (!speed(Baud)) return false;
    __HAL_RCC_LPTIM2_CLK_ENABLE();
    __HAL_RCC_LPTIM3_CLK_ENABLE();
    __HAL_RCC_BDMA2_CLK_ENABLE();
    resetTimers();
    applyClock();
    if (!Interrupts::attach(BDMA2_Channel1_IRQn, transmitted) ||
        !Interrupts::attach(BDMA2_Channel2_IRQn, [] { if (owner_) owner_->receive(); })) {
        Interrupts::detach(BDMA2_Channel1_IRQn);
        return false;
    }
    owner_ = this;
    wake(false);
    GPIO_InitTypeDef pin{};
    pin.Pin = Tx; pin.Mode = GPIO_MODE_OUTPUT_PP; pin.Pull = GPIO_PULLDOWN; pin.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOA, &pin);
    pin.Pin = Rx; pin.Mode = GPIO_MODE_INPUT; pin.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA, &pin);
    return true;
}

bool Uart::supports(unsigned baud) const {
    bool listed = false;
    for (unsigned s : Speeds) listed |= s == baud;
    return listed && UartClock::choose(baud, pll3Hz_, clkpHz_) != UartClock::Source::None;
}
bool Uart::speed(unsigned baud) {
    if (!supports(baud)) return false;
    baud_ = baud;
    source_ = UartClock::choose(baud, pll3Hz_, clkpHz_);
    return true;
}
uint32_t Uart::clockHz() const { return source_ == UartClock::Source::Pll3 ? pll3Hz_ : clkpHz_; }
// Only with both timers stopped (reset by stopHardware() or open()): the kernel clock and PA14's edge
// rate for the speed, faster edges above PLL3's speeds.
void Uart::applyClock() {
    if (applied_ != source_) {
        const bool pll3 = source_ == UartClock::Source::Pll3;
        __HAL_RCC_LPTIM2_CONFIG(pll3 ? RCC_LPTIM2CLKSOURCE_PLL3 : RCC_LPTIM2CLKSOURCE_CLKP);
        __HAL_RCC_LPTIM3_CONFIG(pll3 ? RCC_LPTIM3CLKSOURCE_PLL3 : RCC_LPTIM3CLKSOURCE_CLKP);
        applied_ = source_;
    }
    constexpr unsigned Shift = 2 * 14; // PA14 in OSPEEDR.
    const uint32_t edge = baud_ > Speeds[2] ? GPIO_SPEED_FREQ_MEDIUM : GPIO_SPEED_FREQ_LOW;
    GPIOA->OSPEEDR = (GPIOA->OSPEEDR & ~(3U << Shift)) | (edge << Shift);
}

void Uart::close() {
    if (owner_ != this) return;
    yieldBus();
    Interrupts::detach(BDMA2_Channel1_IRQn);
    Interrupts::detach(BDMA2_Channel2_IRQn);
    GPIO_InitTypeDef pin{};
    pin.Mode = GPIO_MODE_AF_PP; pin.Alternate = GPIO_AF0_SWJ; pin.Speed = GPIO_SPEED_FREQ_LOW;
    pin.Pin = Rx; pin.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA, &pin);
    pin.Pin = Tx; pin.Pull = GPIO_PULLDOWN;
    HAL_GPIO_Init(GPIOA, &pin);
    __HAL_RCC_LPTIM2_CLK_DISABLE();
    __HAL_RCC_LPTIM3_CLK_DISABLE();
    owner_ = nullptr;
    result_ = Result::Idle;
    baud_ = Baud;
}

void Uart::wake(bool high) {
    GPIOA->BSRR = high ? Tx : TxReset;
    if (wakeHigh_ != high) wakeChangedAt_ = Board::milliseconds();
    wakeHigh_ = high;
}

unsigned Uart::capacity() { return UartBits::capacity(TransferBytes); }
unsigned Uart::capacityAt(unsigned baud) {
    // Bound TX time by the former maximum at the slowest negotiated rate.
    const unsigned slowCapacity = UartBits::capacity(TransferBytes - RingSamples);
    return std::min(capacity(), unsigned(uint64_t(slowCapacity) * baud / Speeds[1]));
}

bool Uart::begin() {
    if (owner_ != this || result_ != Result::Idle || scratch_) return false;
    scratch_ = JsonWorkspace::borrowText(yieldBus);
    return scratch_ != nullptr;
}
// The encoded bytes wait at the scratch's end; send() expands them, front to back, into the bits
// after the decoder (UartBits: each byte is read before the bits reach it).
uint8_t *Uart::area(unsigned bytes) {
    if (!scratch_ || bytes > capacity()) return nullptr;
    return reinterpret_cast<uint8_t *>(scratch_ + Scratch - bytes);
}
void Uart::cancel() {
    if (!scratch_ || result_ == Result::Busy) return;
    JsonWorkspace::returnText();
    scratch_ = nullptr;
}

bool Uart::send(unsigned bytes, bool collectReply) {
    if (!scratch_ || result_ != Result::Idle || !bytes || bytes > capacity()) return false;
    const auto *encoded = reinterpret_cast<const uint8_t *>(scratch_ + Scratch - bytes);
    auto *bits = reinterpret_cast<uint8_t *>(scratch_ + DecoderBytes);
    if (!highByteIsOurs()) { finish(Result::PinConflict); return true; }
    // The rest of ODR's high byte stays as it is.
    const uint8_t low = uint8_t((GPIOA->ODR >> 8) & ~TxBit), high = uint8_t(low | TxBit);
    txBytes_ = UartBits::expand(encoded, bytes, low, high, bits);
    receiving_ = collectReply;
    applyClock();
    const uint32_t ticks = clockHz() / baud_;
    rxSamples_ = uint32_t(uint64_t(baud_) * UartSamples::PerBit * ReplyWindowUs / 1000000u);
    if (!prepare(*LPTIM2, ticks) || (receiving_ && !prepare(*LPTIM3, ticks / UartSamples::PerBit))) {
        finish(Result::Fault);
        return true;
    }
    if (receiving_) new (scratch_) UartSamples();
    halves_ = 0;
    reply_.size = 0;
    BDMA2->IFCR = TxFlags | RxFlags;
    DMAMUX2_RequestGenStatus->RGCFR = DMAMUX_RGCFR_COF0 | DMAMUX_RGCFR_COF1;
    DMAMUX2_Channel1->CCR = BDMA_REQUEST_GENERATOR0;
    BDMA2_Channel1->CPAR = reinterpret_cast<uint32_t>(&GPIOA->ODR) + 1u;
    BDMA2_Channel1->CM0AR = reinterpret_cast<uint32_t>(bits);
    BDMA2_Channel1->CNDTR = txBytes_;
    BDMA2_Channel1->CCR = BDMA_CCR_DIR | BDMA_CCR_MINC | BDMA_CCR_TCIE | BDMA_CCR_TEIE;
    if (receiving_) {
        DMAMUX2_Channel2->CCR = BDMA_REQUEST_GENERATOR1;
        BDMA2_Channel2->CPAR = reinterpret_cast<uint32_t>(&GPIOA->IDR) + 1u;
        BDMA2_Channel2->CM0AR = reinterpret_cast<uint32_t>(ring(scratch_));
        BDMA2_Channel2->CNDTR = RingSamples;
        BDMA2_Channel2->CCR = BDMA_CCR_MINC | BDMA_CCR_CIRC | BDMA_CCR_HTIE | BDMA_CCR_TCIE | BDMA_CCR_TEIE;
    }
    // The bits, the reply window and a slow interrupt's margin.
    const uint64_t microseconds = uint64_t(txBytes_) * 1000000u / baud_ + (receiving_ ? ReplyWindowUs : 0) + 2000u;
    limit_ = uint32_t(uint64_t(SystemCoreClock) * microseconds / 1000000u);
    __DMB();
    result_ = Result::Busy;
    started_ = DWT->CYCCNT;
    BDMA2_Channel1->CCR |= BDMA_CCR_EN;
    DMAMUX2_RequestGenerator0->RGCR = TxEvent;
    LPTIM2->CR = LPTIM_CR_ENABLE | LPTIM_CR_CNTSTRT;
    return true;
}

// The last bit is out: the reply's sampling starts now (its timer was prepared with the transmit's).
void Uart::transmitted() {
    Uart *uart = owner_;
    const uint32_t flags = BDMA2->ISR;
    BDMA2->IFCR = TxFlags;
    if (!uart || uart->result_ != Result::Busy) return;
    DMAMUX2_RequestGenerator0->RGCR = 0;
    if (flags & BDMA_ISR_TEIF1) { uart->stopHardware(); uart->result_ = Result::Fault; return; }
    if (!(flags & BDMA_ISR_TCIF1)) return;
    if (!uart->receiving_) { uart->stopHardware(); uart->result_ = Result::Done; return; }
    // TX is complete. RX can overwrite the shared transfer storage now.
    BDMA2_Channel2->CCR |= BDMA_CCR_EN;
    DMAMUX2_RequestGenerator1->RGCR = RxEvent;
    LPTIM3->CR = LPTIM_CR_ENABLE | LPTIM_CR_CNTSTRT;
}
// Half or all of the ring sampled: decode what is complete; a frame, or the window gone, ends it.
void Uart::receive() {
    const uint32_t flags = BDMA2->ISR;
    BDMA2->IFCR = RxFlags;
    if (result_ != Result::Busy || !receiving_) return;
    if (flags & BDMA_ISR_TEIF2) { stopHardware(); result_ = Result::Fault; return; }
    // Each flag is one more half of the ring complete (both: this interrupt came late).
    halves_ += ((flags & BDMA_ISR_HTIF2) ? 1u : 0u) + ((flags & BDMA_ISR_TCIF2) ? 1u : 0u);
    const uint32_t sampled = halves_ * (RingSamples / 2);
    if (decoder(scratch_).advance(ring(scratch_), RingMask, sampled, uint8_t(Rx >> 8), reply_) || sampled >= rxSamples_) {
        stopHardware();
        result_ = Result::Done;
    }
}

void Uart::stopHardware() {
    // Withdraw both request sources before returning the SRAM4 loan or arming the ADC.
    DMAMUX2_RequestGenerator0->RGCR = 0;
    DMAMUX2_RequestGenerator1->RGCR = 0;
    resetTimers();
    BDMA2_Channel1->CCR = 0;
    BDMA2_Channel2->CCR = 0;
    BDMA2->IFCR = TxFlags | RxFlags;
    NVIC_ClearPendingIRQ(BDMA2_Channel1_IRQn);
    NVIC_ClearPendingIRQ(BDMA2_Channel2_IRQn);
    wake(false);
    __DSB();
}

void Uart::finish(Result result) {
    NVIC_DisableIRQ(BDMA2_Channel1_IRQn);
    NVIC_DisableIRQ(BDMA2_Channel2_IRQn);
    const auto observed = result_;
    if (observed == Result::Busy) stopHardware();
    else if (observed == Result::Done || observed == Result::Fault) result = observed;
    if (result != Result::Done) reply_.size = 0;
    JsonWorkspace::returnText();
    scratch_ = nullptr;
    result_ = result;
    NVIC_EnableIRQ(BDMA2_Channel1_IRQn);
    NVIC_EnableIRQ(BDMA2_Channel2_IRQn);
}

void Uart::collect() {
    if (!scratch_) return;
    const Result now = result_;
    if (now == Result::Done || now == Result::Fault) finish(now);
    else if (now == Result::Busy && uint32_t(DWT->CYCCNT - started_) >= limit_) finish(Result::Fault);
}

void Uart::yieldBus() {
    if (!owner_) return;
    // DMA can have completed while LVGL was waiting. Preserve that reply before returning SRAM4.
    owner_->collect();
    if (owner_->result_ == Result::Busy) owner_->finish(Result::Interrupted);
    else if (owner_->scratch_) owner_->cancel();
    if (owner_->wakeHigh_) owner_->wake(false);
}

Uart::Result Uart::poll(Frame &reply) {
    collect();
    const auto result = result_;
    if (result == Result::Busy || result == Result::Idle) return result;
    // The interrupt may have completed after collect() read Busy. Return the scratch before
    // consuming that completion, or begin() will refuse all subsequent transactions.
    if (scratch_) finish(result);
    if (result == Result::Done && receiving_) reply = reply_;
    result_ = Result::Idle;
    return result;
}
}
#endif
