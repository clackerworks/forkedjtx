program ft8encode
  ! Minimal standalone FT8 / FT4 77-bit message -> tone encoder for forkedjtxd.
  ! Usage:
  !   ft8encode "CQ VE4FEB/W5"          (79 FT8 8-FSK tones)
  !   ft8encode --ft4 "CQ VE4FEB/W5"    (103 FT4 4-FSK tones)
  implicit none
  character(len=37) :: arg1, msg, msgsent
  integer*1 :: msgbits(77)
  integer :: itone8(79), itone4(103), i3, n3, nargs, i
  logical :: is_ft4

  nargs = command_argument_count()
  if (nargs < 1) then
     write(0,'(a)') 'Usage: ft8encode [--ft4] "<message>"'
     stop 1
  end if

  arg1 = ' '
  msg = ' '
  call get_command_argument(1, arg1)
  is_ft4 = (trim(arg1) == '--ft4')
  if (is_ft4) then
     if (nargs < 2) then
        write(0,'(a)') 'Usage: ft8encode --ft4 "<message>"'
        stop 1
     end if
     call get_command_argument(2, msg)
     call genft4(msg, 0, msgsent, msgbits, itone4)
     if (index(msgsent, '*** bad message ***') > 0) then
        write(0,'(a)') 'ERR bad FT4 message'
        stop 2
     end if
     write(*,'(a,103(1x,i0))') 'TONES', (itone4(i), i=1,103)
     write(*,'(a,a)') 'MSG ', trim(msgsent)
  else
     msg = arg1
     call genft8(msg, i3, n3, msgsent, msgbits, itone8)
     if (index(msgsent, '*** bad message ***') > 0) then
        write(0,'(a)') 'ERR bad FT8 message'
        stop 2
     end if
     write(*,'(a,79(1x,i0))') 'TONES', (itone8(i), i=1,79)
     write(*,'(a,a)') 'MSG ', trim(msgsent)
  end if
end program ft8encode
