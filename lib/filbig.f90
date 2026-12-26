subroutine filbig(dd,npts,f0,newdat,c4a,n4,sq0)

! Filter and downsample the real data in array dd(npts), sampled at 12000 Hz.
! Output is complex, sampled at 1378.125 Hz.

  use, intrinsic :: iso_c_binding
  use timer_module, only: timer
  interface
     type(c_ptr) function pfft_make_r2c_f(n) bind(C, name="pfft_make_r2c_f")
       use, intrinsic :: iso_c_binding
       integer(c_int), value :: n
     end function pfft_make_r2c_f
     subroutine pfft_destroy_r2c_f(plan) bind(C, name="pfft_destroy_r2c_f")
       use, intrinsic :: iso_c_binding
       type(c_ptr), value :: plan
     end subroutine pfft_destroy_r2c_f
     subroutine pfft_exec_r2c_f(plan, in_r, out_c) bind(C, name="pfft_exec_r2c_f")
       use, intrinsic :: iso_c_binding
       type(c_ptr), value :: plan
       real(c_float), intent(in) :: in_r(*)
       complex(c_float_complex), intent(out) :: out_c(*)
     end subroutine pfft_exec_r2c_f
     type(c_ptr) function pfft_make_c2c_f(n) bind(C, name="pfft_make_c2c_f")
       use, intrinsic :: iso_c_binding
       integer(c_int), value :: n
     end function pfft_make_c2c_f
     subroutine pfft_destroy_c2c_f(plan) bind(C, name="pfft_destroy_c2c_f")
       use, intrinsic :: iso_c_binding
       type(c_ptr), value :: plan
     end subroutine pfft_destroy_c2c_f
     subroutine pfft_exec_c2c_f(plan, in_c, out_c, sign) bind(C, name="pfft_exec_c2c_f")
       use, intrinsic :: iso_c_binding
       type(c_ptr), value :: plan
       complex(c_float_complex), intent(in) :: in_c(*)
       complex(c_float_complex), intent(out) :: out_c(*)
       integer(c_int), value :: sign
     end subroutine pfft_exec_c2c_f
  end interface

  parameter (NSZ=3413)
  parameter (NFFT1=672000,NFFT2=77175,NH2=38587)
  parameter (NZ2=1000)
  real*4  dd(npts)                           !Input data
  real*4 rca(NFFT1)
  complex ca(NFFT1/2+1)                      !FFT of input
  complex c4a(NFFT2)                         !Output data
  real*4 s(NZ2)
  real*8 df
  real halfpulse(8)                 !Impulse response of filter (one sided)
  complex cfilt(NFFT2)                       !Filter (complex; imag = 0)
  real rfilt(NFFT2)                          !Filter (real)
  type(C_PTR) :: plan1,plan2,plan3           !Pointers to FFTW plans
  logical first
  equivalence (rfilt,cfilt),(rca,ca)
  data first/.true./
  data halfpulse/114.97547150,36.57879257,-20.93789101,              &
       5.89886379,1.59355187,-2.49138308,0.60910773,-0.04248129/
  common/refspec/dfref,ref(NSZ)
  common/patience/npatience,nthreads
  save first,plan1,plan2,plan3,rfilt,cfilt,df,ca

  if(npts.lt.0) go to 900                    !Clean up at end of program

  if(first) then
! Plan the FFTs just once
     !$omp critical(pfft)
     plan1=pfft_make_r2c_f(int(nfft1, c_int))
     plan2=pfft_make_c2c_f(int(nfft2, c_int))
     plan3=pfft_make_c2c_f(int(nfft2, c_int))
     !$omp end critical(pfft)

! Convert impulse response to filter function
     do i=1,nfft2
        cfilt(i)=0.
     enddo
     fac=0.00625/nfft1
     cfilt(1)=fac*halfpulse(1)
     do i=2,8
        cfilt(i)=fac*halfpulse(i)
        cfilt(nfft2+2-i)=fac*halfpulse(i)
     enddo
     call pfft_exec_c2c_f(plan3,cfilt,cfilt,1_c_int)

     base=real(cfilt(NH2+1))
     do i=1,nfft2
        rfilt(i)=real(cfilt(i))-base
     enddo

     df=12000.d0/nfft1
     first=.false.
  endif

! When new data comes along, we need to compute a new "big FFT"
! If we just have a new f0, continue with the existing data in ca.

  if(newdat.ne.0) then
     call timer('FFTbig  ',0)
     nz=min(npts,nfft1)
     rca(1:nz)=dd(1:nz)
     rca(nz+1:)=0.
     call pfft_exec_r2c_f(plan1,rca,ca)
     call timer('FFTbig  ',1)

     ib=0
     do j=1,NSZ
        ia=ib+1
        ib=nint(j*dfref/df)
        fac=sqrt(min(30.0,1.0/ref(j)))
        ca(ia:ib)=fac*conjg(ca(ia:ib))
     enddo
     newdat=0
  endif

! NB: f0 is the frequency at which we want our filter centered.
!     i0 is the bin number in ca closest to f0.
  call timer('loops   ',0)
  i0=nint(f0/df) + 1
  do i=1,NH2                               !Copy data into c4a and apply
     j=i0+i-1                              !the filter function
     if(j.ge.1 .and. j.le.nfft1/2+1) then
        c4a(i)=rfilt(i)*ca(j)
     else
        c4a(i)=0.
     endif
  enddo
  do i=NH2+1,nfft2
     j=i0+i-1-nfft2
!     if(j.lt.1) j=j+nfft1                  !nfft1 was nfft2
     if(j.ge.1) then
        c4a(i)=rfilt(i)*ca(j)
     else
        c4a(i)=rfilt(i)*conjg(ca(2-j))
     endif
  enddo

  nadd=77                                   !nfft2/NZ2=77
  i=0
  do j=1,NZ2
     s(j)=0.
     do n=1,nadd
        i=i+1
        s(j)=s(j) + real(c4a(i))**2 + aimag(c4a(i))**2
     enddo
  enddo
  call pctile(s,NZ2,30,sq0)
  call timer('loops   ',1)

! Do the short reverse transform, to go back to time domain.
  call timer('FFTsmall',0)
  call pfft_exec_c2c_f(plan2,c4a,c4a,-1_c_int)
  call timer('FFTsmall',1)
  n4=min(npts/8,nfft2)
  return

900 continue

  !$omp critical(pfft)
  if (.not. first) then
     call pfft_destroy_r2c_f(plan1)
     call pfft_destroy_c2c_f(plan2)
     call pfft_destroy_c2c_f(plan3)
     first=.true.
  endif
  !$omp end critical(pfft)
  
  return
end subroutine filbig
