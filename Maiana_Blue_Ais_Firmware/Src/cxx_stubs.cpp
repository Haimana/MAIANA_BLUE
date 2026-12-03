/*
  MAIANA Blue firmware (4.6.3): minimal C++ runtime hooks.

  The firmware is built with -fno-exceptions -fno-rtti, but libstdc++'s
  std::string / std::vector / std::map and the default operator new still
  reference std::__throw_*(), __cxa_pure_virtual and std::terminate. Those
  pull in the whole exception runtime (__cxa_throw, eh_alloc emergency pool
  with its static constructor, the verbose terminate handler and the
  __cxa_demangle demangler): about 33 KB of flash that never runs normally.

  Defining these symbols here keeps the linker from pulling those archive
  members. Every path that would have thrown or terminated now goes to
  Error_Handler(), which breaks into an attached debugger or otherwise
  performs a clean NVIC_SystemReset().
*/

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <new>

extern "C" void Error_Handler(uint8_t i);

#define CXX_FATAL_CODE 0xC0

static void __attribute__((noreturn)) cxx_fatal()
{
  Error_Handler(CXX_FATAL_CODE);
  for (;;) {}
}

extern "C"
{
  void __cxa_pure_virtual() { cxx_fatal(); }
  void __cxa_deleted_virtual() { cxx_fatal(); }
  void abort() { cxx_fatal(); }

  /*
   * libstdc++'s prebuilt std::string (string-inst.o) is compiled with
   * exceptions, so its cleanup/catch landing pads and unwind tables refer to
   * the personality routines below. They only run while an exception is
   * being unwound, and nothing can throw any more (every std::__throw_*
   * resets above), so these are unreachable; they fail safe if ever hit.
   * Defining them keeps eh_personality/eh_catch/eh_terminate (libstdc++)
   * and unwind-arm/pr-support (libgcc) out of the image.
   */
  int __gxx_personality_v0() { cxx_fatal(); }
  int __aeabi_unwind_cpp_pr0() { cxx_fatal(); }
  int __aeabi_unwind_cpp_pr1() { cxx_fatal(); }
  int __aeabi_unwind_cpp_pr2() { cxx_fatal(); }
  void *__cxa_begin_catch(void *) { cxx_fatal(); }
  void __cxa_end_catch() { cxx_fatal(); }
  void __cxa_end_cleanup() { cxx_fatal(); }
}

namespace std
{
  void __throw_bad_exception() { cxx_fatal(); }
  void __throw_bad_alloc() { cxx_fatal(); }
  void __throw_bad_array_new_length() { cxx_fatal(); }
  void __throw_bad_cast() { cxx_fatal(); }
  void __throw_bad_typeid() { cxx_fatal(); }
  void __throw_logic_error(const char *) { cxx_fatal(); }
  void __throw_domain_error(const char *) { cxx_fatal(); }
  void __throw_invalid_argument(const char *) { cxx_fatal(); }
  void __throw_length_error(const char *) { cxx_fatal(); }
  void __throw_out_of_range(const char *) { cxx_fatal(); }
  void __throw_out_of_range_fmt(const char *, ...) { cxx_fatal(); }
  void __throw_runtime_error(const char *) { cxx_fatal(); }
  void __throw_range_error(const char *) { cxx_fatal(); }
  void __throw_overflow_error(const char *) { cxx_fatal(); }
  void __throw_underflow_error(const char *) { cxx_fatal(); }
  void __throw_bad_function_call() { cxx_fatal(); }
}

namespace __gnu_cxx
{
  void __verbose_terminate_handler() { cxx_fatal(); }
}

// Non-throwing allocation: running out of heap is fatal (reset), never a throw.
void *operator new(size_t n)
{
  void *p = malloc(n ? n : 1);
  if ( !p )
    cxx_fatal();
  return p;
}

void *operator new[](size_t n)
{
  return operator new(n);
}

void *operator new(size_t n, const std::nothrow_t &) noexcept
{
  return malloc(n ? n : 1);
}

void *operator new[](size_t n, const std::nothrow_t &) noexcept
{
  return malloc(n ? n : 1);
}

void operator delete(void *p) noexcept { free(p); }
void operator delete[](void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }
void operator delete[](void *p, size_t) noexcept { free(p); }
