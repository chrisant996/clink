/* search.c - code for non-incremental searching in emacs and vi modes. */

/* Copyright (C) 1992-2025 Free Software Foundation, Inc.

   This file is part of the GNU Readline Library (Readline), a library
   for reading lines of text with interactive input and history editing.      

   Readline is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Readline is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Readline.  If not, see <http://www.gnu.org/licenses/>.
*/

#define READLINE_LIBRARY

#if defined (HAVE_CONFIG_H)
#  include <config.h>
#endif

#include <sys/types.h>
#include <stdio.h>

#if defined (HAVE_UNISTD_H)
#  include <unistd.h>
#endif

#if defined (HAVE_STDLIB_H)
#  include <stdlib.h>
#else
#  include "ansi_stdlib.h"
#endif

#include "rldefs.h"
#include "rlmbutil.h"

#include "readline.h"

#include "rlprivate.h"
#include "xmalloc.h"

/* begin_clink_change */
int
find_streqn (const char *a, const char *b, int len)
{
  if (!len)
    return 1;

  if (!_rl_search_case_fold)
    return STREQN (a, b, len);

#if defined (HANDLE_MULTIBYTE)
  if (MB_CUR_MAX > 1 && rl_byte_oriented == 0)
    {
      size_t v1, v2;
      mbstate_t ps1, ps2;
      WCHAR_T wc1, wc2;
      size_t lenb;

      memset (&ps1, 0, sizeof (ps1));
      memset (&ps2, 0, sizeof (ps2));
      lenb = strlen (b);

      do
	{
	  v1 = MBRTOWC (&wc1, a, len, &ps1);
	  v2 = MBRTOWC (&wc2, b, lenb, &ps2);
	  if (v1 == 0 && v2 == 0)
	    return 1;
	  else if (MB_INVALIDCH (v1) || MB_INVALIDCH (v2))
	    {
	      if (*a != *b)		/* do byte comparison */
		return 0;
	      a++; b++; len--; lenb--;
	      continue;
	    }
	  wc1 = towlower (wc1);
	  wc2 = towlower (wc2);
	  if (wc1 != wc2)
	    return 0;
	  a += v1;
	  b += v1;
	  len -= v1;
	  lenb -= v2;
	}
      while (len != 0);
      return 1;
    }
#endif

  return (_rl_strnicmp (a, b, len) == 0);
}
/* end_clink_change */
