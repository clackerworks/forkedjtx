subroutine four2a(a,nfft,ndim,isign,iform)

! 1D single-precision FFT backed by PocketFFT (float precision).
! Matches WSJT-X / FFTW3 layout and unnormalized sign conventions:
!   isign=-1, iform= 1 : complex-to-complex forward
!   isign=+1, iform= 1 : complex-to-complex backward
!   isign=-1, iform= 0 : real-to-complex (FFTW3 half-complex layout)
!   isign=+1, iform=-1 : complex-to-real (FFTW3 half-complex layout)
!   nfft < 0           : destroy cached plans

  use, intrinsic :: iso_c_binding
  implicit none

  real(c_float), intent(inout) :: a(*)
  integer, intent(in) :: nfft, ndim, isign, iform

  interface
     subroutine pfft_four2a_f(a, nfft, isign, iform) bind(C, name="pfft_four2a_f")
       use, intrinsic :: iso_c_binding
       real(c_float), intent(inout) :: a(*)
       integer(c_int), value :: nfft, isign, iform
     end subroutine pfft_four2a_f
  end interface

  if (ndim .eq. -999) return
  call pfft_four2a_f(a, int(nfft, c_int), int(isign, c_int), int(iform, c_int))
end subroutine four2a
