program ft8encode
  ! Minimal standalone FT8 77-bit message -> 79-tone encoder for forkedjtxd.
  ! Usage: ft8encode "CQ VE4FEB/W5"
  ! Output:
  !   TONES t1 t2 ... t79
  !   MSG <unpacked_message>
  implicit none
  character(len=37) :: msg, msgsent
  integer*1 :: msgbits(77)
  integer :: itone(79), i3, n3, nargs, i

  nargs = command_argument_count()
  if (nargs < 1) then
     write(0,'(a)') 'Usage: ft8encode "<message>"'
     stop 1
  end if

  msg = ' '
  call get_command_argument(1, msg)
  call genft8(msg, i3, n3, msgsent, msgbits, itone)

  if (index(msgsent, '*** bad message ***') > 0) then
     write(0,'(a)') 'ERR bad FT8 message'
     stop 2
  end if

  write(*,'(a,79(1x,i0))') 'TONES', (itone(i), i=1,79)
  write(*,'(a,a)') 'MSG ', trim(msgsent)
end program ft8encode
