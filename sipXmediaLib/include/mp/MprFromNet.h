//  
// Copyright (C) 2026 SIP Spectrum, Inc.  All rights reserved.
// Licensed to SIPfoundry under a Contributor Agreement.
//
// Copyright (C) 2006-2012 SIPez LLC.  All rights reserved.
//
// Copyright (C) 2004-2008 SIPfoundry Inc.
// Licensed by SIPfoundry under the LGPL license.
//
// Copyright (C) 2004-2006 Pingtel Corp.  All rights reserved.
// Licensed to SIPfoundry under a Contributor Agreement.
//
// $$
///////////////////////////////////////////////////////////////////////////////


#ifndef _MprFromNet_h_
#define _MprFromNet_h_

#include "rtcp/RtcpConfig.h"

// SYSTEM INCLUDES
#ifdef _WIN32 /* [ */
#include <winsock2.h>
#endif /* _WIN32 ] */

// APPLICATION INCLUDES
#include <os/OsMsgQ.h>
#include <sdp/SdpMediaLine.h>
#include "os/OsDefs.h"
#include "mp/MpUdpBuf.h"
#include "mp/MpRtpBuf.h"
#include "mp/MpSrtp.h"
#ifdef INCLUDE_RTCP /* [ */
#include "rtcp/IRTPDispatch.h"
#include "rtcp/INetDispatch.h"
#else
#include <mp/NetInTask.h>
#endif /* INCLUDE_RTCP ] */

// DEFINES
// MACROS
// EXTERNAL FUNCTIONS
// EXTERNAL VARIABLES
// CONSTANTS
// STRUCTS
// TYPEDEFS
// FORWARD DECLARATIONS
class MprDecode;
class MprDejitter;
class MprRtpDispatcher;
class OsEvent;
class OsSocket;
class MpResourceMsg;
class NetInTask;
class UtlString;
class MpFlowGraphBase;
class MpDtls;

/// The "From Network" media processing resource
class MprFromNet
{
/* //////////////////////////// PUBLIC //////////////////////////////////// */
public:

/* ============================ CREATORS ================================== */
///@name Creators
//@{

     /// Constructor
   MprFromNet();

     /// Destructor
   virtual ~MprFromNet();

//@}

/* ============================ MANIPULATORS ============================== */
///@name Manipulators
//@{
   /// Handle message to manipulate this
   UtlBoolean handleMessage(MpResourceMsg& rMsg);

   /// @brief send a message to a resource containing a MprFromNet to set sockets
   static OsStatus setSockets(const UtlString& resourceName, OsMsgQ& flowgraphMessageQueue, OsSocket* rtpSocket, OsSocket* rtcpSocket);

     /// @brief Set the inbound RTP and RTCP sockets.
   OsStatus setSockets(OsSocket& rRtpSocket, OsSocket& rRtcpSocket);
     /**< @returns Always OS_SUCCESS for now. */


   /// @brief send a message to a resource containing a MprFromNet to reset sockets
   static OsStatus resetSockets(const UtlString& resourceName, OsMsgQ& flowgraphMessageQueue);

     /// @brief Unregister the inbound RTP and RTCP sockets.
   OsStatus resetSockets();
     /**< @returns Always OS_SUCCESS for now. */

     /// Take in a buffer from the NetIn task
   OsStatus pushPacket(const MpUdpBufPtr &buf, bool isRtcp);

     /// Enable/disable discarding of given RTP stream.
   OsStatus enableSsrcDiscard(UtlBoolean enable, RtpSRC ssrc);
     /**<
     *  @param[in] enable - should given stream be discarded or not.
     *  @param[in] ssrc - SSRC of the stream to discard. If \p enable is
     *             FALSE, then \p ssrc is ignored.
     *
     *  @note Only one stream at a time can be discarded. This functionality
     *        is designed to discard looped local back packets.
     *
     *  @returns Always OS_SUCCESS for now.
     */

     /// Set RTP dispatcher instance
   OsStatus setRtpDispatcher(MprRtpDispatcher *pRtpDispatcher);
     /**<
     *  @note Must be called right after object construction!
     */

   /// Install inbound (unprotect) key material.
   ///
   /// keyUse selects which of the two receive contexts it lands in.  RTP and
   /// RTCP are kept in separate MpSrtp instances because DTLS-SRTP without
   /// rtcp-mux runs a separate association per port (RFC 5764 section 3), so
   /// the two streams genuinely have unrelated master keys.  With SDES, or
   /// with rtcp-mux, the same key is simply installed in both.
   UtlBoolean setSrtpParams(SdpMediaLine::SdpCryptoSuiteType cryptoSuite,
                            const UtlString& cryptoKey,
                            MpSrtpKeyUse keyUse = MP_SRTP_KEY_USE_RTP_AND_RTCP);

   /// Number of inbound RTP packets accepted, and of inbound RTCP packets
   /// accepted (classified, ungated, unprotected).
   ///
   /// These are diagnostic counters incremented on the NetInTask thread and
   /// read from whichever thread asks. Reading an int that another thread is
   /// incrementing can miss the very latest packet, which does not matter for
   /// the questions they answer: is media arriving, is the peer's RTCP getting
   /// through, is anything being silently discarded.
   int getRtpPacketCount() const  { return mNumPktsRtp; }
   int getRtcpPacketCount() const { return mNumPktsRtcp; }

   /// Post an MPRM_SET_RTCP_MUX to the named resource.
   static OsStatus setRtcpMux(const UtlString& resourceName,
                              OsMsgQ& flowgraphMessageQueue,
                              UtlBoolean enabled);

   /// Enable RFC 5761 RTP/RTCP multiplexing on this connection.
   ///
   /// When enabled, RTCP no longer arrives on its own socket, so a packet's
   /// kind can no longer be inferred from which socket delivered it.
   /// pushPacket classifies by packet type instead.
   ///
   /// When disabled, RTCP that arrives on the RTP socket is dropped.  Marked
   /// packets with an RTP payload type of 64-95 look the same, so they are too.
   ///
   /// The RTCP socket stays registered with NetInTask on purpose: RFC 5761
   /// section 5.1.1 requires an offerer that proposed rtcp-mux to keep
   /// receiving RTCP on the separate port until the answer settles the
   /// question, and a peer that declined will keep using it.
   ///
   /// Runs on the media thread, from MpRtpInputConnection::handleMessage.
   void setRtcpMux(UtlBoolean enabled);

   /// Wire in a per-connection DTLS-SRTP handshake engine. After
   /// this is called, inbound packets that are DTLS records (per RFC
   /// 7983 first-byte demux) are fed to the engine instead of the
   /// SRTP unprotect path. The pointer is borrowed.
   /// Posted from MpRtpInputConnection::handleMessage in response to
   /// an MpSetDtlsParamsMsg. Always runs on the media thread.
   ///
   /// forRtcpTransport selects which engine this is.  Without rtcp-mux a
   /// connection has two: one handshaking over the RTP socket, one over the
   /// RTCP socket.  Records are routed to whichever engine owns the socket
   /// they arrived on.
   void setDtls(MpDtls* pDtls, const UtlString& resourceName,
                UtlBoolean forRtcpTransport = FALSE);

//@}

/* ============================ ACCESSORS ================================= */
///@name Accessors
//@{

#ifdef INCLUDE_RTCP /* [ */   
     /// @brief These accessors were added by DMG to allow a Connection to access and modify
     /// RTP and RTCP stream informations
   void setDispatchers(IRTPDispatch *piRTPDispatch, INetDispatch *piRTCPDispatch);

#else /* INCLUDE_RTCP ] [ */
     /// retrieve the RR info needed to complete an RTCP packet
   OsStatus getRtcpStats(MprRtcpStats& stats);
#endif /* INCLUDE_RTCP ] */

   // For debug purposes allow labeling this with the containing flowgraph
   OsStatus setFlowGraph(MpFlowGraphBase* flowgraph);

//@}

/* ============================ INQUIRY =================================== */
///@name Inquiry
//@{

//@}

/* //////////////////////////// PROTECTED ///////////////////////////////// */
protected:

/* //////////////////////////// PRIVATE /////////////////////////////////// */
private:
   OsMutex          mDiscardCtlMutex;
   OsMutex          mRegistrationSyncMutex;
   NetInTask*       mNetInTask;
   UtlBoolean       mRegistered;
   MprRtpDispatcher* mpRtpDispatcher;
   UtlBoolean       mDiscardSelectedStream;
   RtpSRC           mDiscardedSSRC;
   MpFlowGraphBase* mpFlowGraph;
     /// Pick the DTLS engine a retransmit / handshake-timeout message is for.
     /// See MpDtls::postTimerMessage for how the transport is carried.
   MpDtls* dtlsEngineForTimerMsg(const MpResourceMsg& rMsg) const;

   UtlBoolean       mRtcpMux; ///< RFC 5761: RTP and RTCP share one port.
   MpSrtp           mSrtp;    ///< Inbound RTP unprotect context.
   MpSrtp           mSrtcp;   ///< Inbound RTCP unprotect context. Separate from
                              ///< mSrtp because DTLS-SRTP without rtcp-mux keys
                              ///< the two transports independently.
   MpDtls*          mpDtls;   ///< Borrowed; NULL until DTLS-SRTP configured. Handshakes over the RTP socket.
   MpDtls*          mpDtlsRtcp; ///< Borrowed; NULL unless a second association is running over the RTCP socket (non-muxed DTLS-SRTP).
   UtlString        mDtlsResourceName; ///< Set by setDtls; used to address MpDtlsPacketMsg from the NetInTask thread back to ourselves on the media thread.

#ifdef INCLUDE_RTCP /* [ */
   INetDispatch*    mpiRTCPDispatch;
   IRTPDispatch*    mpiRTPDispatch;
#else /* INCLUDE_RTCP ] [ */
   rtpHandle        mInRtpHandle;
   int              mRtcpCount;
#endif /* INCLUDE_RTCP ] */

   int             mNumPushed;     ///< Total RTP+RTCP pkts received from NetIn
   int             mNumPktsRtcp;   ///< Total RTCP packets received from NetIn
   int             mNumPktsRtp;    ///< Total RTP packets received from NetIn
   int             mNumEncDropped; ///< Encoded RTP packets dropped due to no key
   int             mNumLoopDropped;///< Looped-back mcast RTP packets dropped

#ifndef INCLUDE_RTCP /* [ */
     /// Update the RR info for the current incoming packet
   OsStatus rtcpStats(struct RtpHeader *h);
#endif /* INCLUDE_RTCP ] */

     /// @brief Unregister the inbound RTP and RTCP sockets.
   UtlBoolean resetSocketsInternal(OsEvent *pEvent = NULL);
     /**<
     *  @retval TRUE - operation have been performed, caller can wait for
     *          \p pEvent to be signaled
     *  @retval FALSE - operation havn't been performed and pEvent will
     *          never be signaled.
     */

     /// Parse UDP packet and return filled RTP packet buffer.
   static MpRtpBufPtr parseRtpPacket(const MpUdpBufPtr &buf);
   static MpRtpBufPtr parseRtpPacket(const char* packetData, int packetLength, const in_addr& ip, int udpPort);

     /// Copy constructor (not implemented for this class)
   MprFromNet(const MprFromNet& rMprFromNet);

     /// Assignment operator (not implemented for this class)
   MprFromNet& operator=(const MprFromNet& rhs);

};

/* ============================ INLINE METHODS ============================ */
#endif  // _MprFromNet_h_
