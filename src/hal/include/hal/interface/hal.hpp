#ifndef HAL_HPP
#define HAL_HPP

// core services
#include <hal/interface/cpu.hpp>
#include <hal/interface/interrupt.hpp>
#include <hal/interface/memory_manager.hpp>
#include <hal/interface/process_manager.hpp>
#include <hal/interface/tls.hpp>

// platform services
#include <hal/interface/arch_initializer.hpp>

// peripheral drivers
#include <hal/interface/port_io.hpp>
#include <hal/interface/serial.hpp>
#include <hal/interface/timer.hpp>

#endif
