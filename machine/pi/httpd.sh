#!/bin/sh
# httpd.sh CIRCLE OUT: copy of Circle's web server (and its header) with:
# - A client that stays silent is given up on. Circle waits forever, and a
#   client that goes away while the network is paused (serial-bus mode) never
#   says so: each one then keeps one of the ten workers, until the server
#   refuses everybody.
# - What the REST API (/v1/..., restapi.cpp) needs: PUT, bodies of any type,
#   some header lines, and answers with their own status and header lines.
# - Addresses that are too long are refused (Circle writes past its buffers).
set -e
[ -f "$2/httpdaemon.cpp" ] && [ "$2/httpdaemon.cpp" -nt "$0" ] && exit 0
mkdir -p "$2/circle/net"
H="$1/include/circle/net/httpdaemon.h"
{
    sed -e '/s_nInstanceCount;/q' "$H"
    cat <<'H'

protected:
	boolean RkIsApi (void) const;			// the address starts with /v1/
	void RkReset (void);
	void RkHeader (const char *pLine);		// remembers what the API needs
	void RkBody (void);				// end of the header lines

	boolean m_bRkPut;
	boolean m_bRkRaw;				// the body is not a form
	boolean m_bRkContinue;				// client waits for "100 Continue"
	char m_RkPassword[64];
	char m_RkOrigin[100];
	char m_RkHost[100];
	char m_RkType[40];				// Content-Type without parameters
	char m_RkDisposition[200];
	// the answer; 0: Circle's own
	unsigned m_nRkStatus;
	char m_RkAnswerHeader[200];
	const char *RkURI (void) const { return m_RequestURI; }
	const u8 *RkRaw (unsigned *pLength) const { *pLength = m_nMultipartContentLength; return m_bRkRaw ? (const u8 *) m_pMultipartPointer : 0;	/* 0 too if not all of it came */ }
H
    sed -e '1,/s_nInstanceCount;/d' "$H"
} > "$2/circle/net/httpdaemon.tmp"
{
    sed -e '/^static const char FromHTTPDaemon/,$d' "$1/lib/net/httpdaemon.cpp"
    cat <<'C'
#include <circle/sched/scheduler.h>
#include <circle/timer.h>

/* As CSocket::Receive (blocking), but -1 after 10 seconds without data. Only
   time in which the network runs counts: a pause adds 20 ms at most. */
static int rk_receive (CSocket *pSocket, void *pBuffer, unsigned nLength)
{
	unsigned nIdle = 0, nLast = CTimer::GetClockTicks ();
	while (1)
	{
		const int nResult = pSocket->Receive (pBuffer, nLength, MSG_DONTWAIT);
		if (nResult != 0) return nResult;
		if (nIdle > 10000000) return -1;
		CScheduler::Get ()->MsSleep (1);
		const unsigned nNow = CTimer::GetClockTicks (), nGone = nNow - nLast;
		nIdle += nGone < 20000 ? nGone : 20000;
		nLast = nNow;
	}
}

static const char *rk_status_text (unsigned nStatus)
{
	switch (nStatus)
	{
	case 200: return "OK";
	case 400: return "Bad Request";
	case 403: return "Forbidden";
	case 404: return "Not Found";
	case 412: return "Precondition Failed";
	case 415: return "Unsupported Media Type";
	case 423: return "Locked";
	case 500: return "Internal Server Error";
	case 501: return "Not Implemented";
	default:  return "Unknown";
	}
}

boolean CHTTPDaemon::RkIsApi (void) const
{
	return strncmp (m_RequestURI, "/v1/", 4) == 0;
}

void CHTTPDaemon::RkReset (void)
{
	m_bRkPut = m_bRkRaw = m_bRkContinue = FALSE;
	m_RkPassword[0] = m_RkOrigin[0] = m_RkHost[0] = m_RkType[0] = m_RkDisposition[0] = m_RkAnswerHeader[0] = '\0';
	m_nRkStatus = 0;
	m_pMultipartPointer = 0;
}

void CHTTPDaemon::RkHeader (const char *pLine)
{
	char Expect[20] = "";
	const struct { const char *pName; char *pTo; unsigned nMax; } Lines[] =
	{
		{ "X-Password:",		m_RkPassword,		sizeof m_RkPassword },
		{ "Origin:",			m_RkOrigin,		sizeof m_RkOrigin },
		{ "Host:",			m_RkHost,		sizeof m_RkHost },
		{ "Content-Type:",		m_RkType,		sizeof m_RkType },
		{ "Content-Disposition:",	m_RkDisposition,	sizeof m_RkDisposition },
		{ "Expect:",			Expect,			sizeof Expect },
	};
	for (const auto &l : Lines)
	{
		const unsigned nName = strlen (l.pName);
		unsigned i = 0;
		while (i < nName && pLine[i] && (pLine[i] | 0x20) == (l.pName[i] | 0x20)) i++;
		if (i < nName) continue;
		const char *p = pLine + nName;
		while (*p == ' ' || *p == '\t') p++;
		unsigned n = strlen (p);
		while (n && (p[n-1] == ' ' || p[n-1] == '\t')) n--;
		if (l.pTo == m_RkType) for (unsigned k = 0; k < n; k++) if (p[k] == ';' || p[k] == ' ') n = k;
		if (n >= l.nMax) n = l.nMax-1;		// a password that is cut off is wrong anyway
		memcpy (l.pTo, p, n);
		l.pTo[n] = '\0';
	}
	if (strcasecmp (Expect, "100-continue") == 0) m_bRkContinue = TRUE;
}

/* For the API every body goes into the multipart buffer, whatever its type
   says: curl calls a file a "form" if it is told nothing. */
void CHTTPDaemon::RkBody (void)
{
	if (RkIsApi () && m_nRequestContentLength > 0 && !m_bMultipartFormDataAvailable)
	{
		m_bRequestFormDataAvailable = FALSE;
		m_bMultipartFormDataAvailable = m_bRkRaw = TRUE;
	}
	if (m_bRkContinue && m_nRequestContentLength <= m_nMaxMultipartSize)
	{
		static const char Continue[] = "HTTP/1.1 100 Continue\r\n\r\n";
		m_pSocket->Send (Continue, sizeof Continue-1, MSG_DONTWAIT);
	}
}

C
    sed -n -e 's/m_pSocket->Receive (Buffer, sizeof Buffer, 0)/rk_receive (m_pSocket, Buffer, sizeof Buffer)/' \
        -e "s/^	m_MultipartBoundary\\[0\\] = '.0';/&\\
	RkReset ();/" \
        -e 's/if (nChar == 0)		\/\/ empty line is end of header/if (nChar == 0 \&\& (RkBody (), TRUE))/' \
        -e 's/Status = ParseHeaderField (Line);/{ RkHeader (Line); Status = ParseHeaderField (Line); }/' \
        -e 's/strcmp (pToken, "Content-Type")/strcasecmp (pToken, "Content-Type")/' \
        -e 's/^			strcpy (m_MultipartBoundary, pToken);/			strcpy (m_MultipartBoundary, pToken + (*pToken == 0x22));	\/\/ may be in quotes\
			if (*pToken == 0x22 \&\& strchr (m_MultipartBoundary, 0x22)) *strchr (m_MultipartBoundary, 0x22) = 0;/' \
        -e 's/strcmp (pToken, "Content-Length")/strcasecmp (pToken, "Content-Length")/' \
        -e 's/^	else if (strcmp (pToken, "POST") == 0)/	else if (strcmp (pToken, "PUT") == 0)\
	{\
		m_bRkPut = TRUE;\
	}\
&/' \
        -e 's/^	\/\/ check for parameters/	{\
		const char *pEnd = strchr (m_RequestURI, 0x3f);\
		const unsigned nURI = strlen (m_RequestURI), nPath = pEnd != 0 ? pEnd-m_RequestURI : nURI;\
		if (RkIsApi ())\
		{\
			strcpy (m_RequestPath, "\/v1\/");\
\
			return HTTPOK;\
		}\
		if (nPath > HTTP_MAX_PATH || nURI-nPath > HTTP_MAX_PARAMS)\
		{\
			return HTTPRequestURITooLong;\
		}\
	}\
\
&/' \
        -e '/^	\/\/ process HTTP request/,/^	\/\/ write access log/s/^	if (Status != HTTPOK)/	if (m_nRkStatus != 0)\
	{\
		Status = (THTTPStatus) m_nRkStatus;\
		pStatusMsg = rk_status_text (m_nRkStatus);\
	}\
	else if (Status != HTTPOK)/' \
        -e 's/"Connection: close.r.n"/"Connection: close\\r\\n%s"/' \
        -e 's/pContentType, nContentLength);$/pContentType, nContentLength, m_RkAnswerHeader);/' \
        -e '/^static const char FromHTTPDaemon/,$p' "$1/lib/net/httpdaemon.cpp"
} > "$2/httpdaemon.tmp"
ok=1
for t in 'rk_receive (:2' 'may be in quotes:1' 'RkReset ();:1' 'RkBody ():1' 'RkHeader (Line):1' 'strcasecmp (pToken:2' 'm_bRkPut = TRUE:1' 'nURI-nPath > HTTP:1' '(THTTPStatus) m_nRkStatus:1' 'close\r\n%s:1' 'nContentLength, m_RkAnswerHeader:1'; do
    [ "$(grep -cF -- "${t%:*}" "$2/httpdaemon.tmp")" = "${t##*:}" ] || { echo "httpd.sh: Circle's httpdaemon.cpp has changed (${t%:*})" >&2; ok=0; }
done
[ "$(grep -c 'RkIsApi' "$2/circle/net/httpdaemon.tmp")" = 1 ] || { echo "httpd.sh: Circle's httpdaemon.h has changed" >&2; ok=0; }
[ $ok = 1 ] || exit 1
mv "$2/circle/net/httpdaemon.tmp" "$2/circle/net/httpdaemon.h"
mv "$2/httpdaemon.tmp" "$2/httpdaemon.cpp"
