package net.dvrlive

/**
 * The cameras of the DVR, asked from the user's own relay when there is one, from the DVR itself otherwise (no relay, relay off
 * or without this DVR). Takes the place of a [DvrClient]. Same as windows/src/relayed_dvr.h.
 */
class RelayedDvr(private val config: DvrConfig, private val relay: RelayConfig, private val listener: DvrClient.Listener) :
    DvrClient.Listener, IpCamClient.Listener {

    private val dvr = DvrClient(config, this)
    private val relayed = HashMap<Int, IpCamClient>()              // main thread only
    private val lock = Any()                                       // what follows
    private val wanted = HashSet<Int>()
    private val direct = HashSet<Int>()
    private val states = HashMap<Int, IpCamClient.Status>()
    private var dvrStarted = false
    /** Last state of the DVR itself, which only tells it when it changes. */
    private var dvrState: Pair<DvrClient.State, String?>? = null

    fun start() { if (!relay.used) dvr.start() }

    fun stop() {
        synchronized(lock) { wanted.clear(); direct.clear() }
        relayed.values.forEach { it.stop() }
        dvr.stop()
    }

    /** Starts (or restarts, to get a key frame right away) the live stream of a channel. */
    fun startChannel(ch: Int) {
        if (!relay.used) { dvr.startChannel(ch); return }
        synchronized(lock) { wanted.add(ch) }
        relayed.getOrPut(ch) { IpCamClient(IpCamConfig(ch, enabled = true, host = config.host, dvrCamera = ch + 1), relay, this) }.restart()
    }

    fun stopChannel(ch: Int) {
        if (!relay.used) { dvr.stopChannel(ch); return }
        synchronized(lock) {
            wanted.remove(ch)
            states.remove(ch)
            if (direct.remove(ch)) dvr.stopChannel(ch)
        }
        relayed[ch]?.stop()
    }

    /** Where the picture of a camera comes from. */
    fun viaRelay(ch: Int) = relay.used && synchronized(lock) { ch !in direct }

    // ---- from the relay: one state for all the cameras, what goes wrong is only told when none of them has a picture ----

    override fun onIpState(channel: Int, state: IpCamClient.Status, message: String?) {
        synchronized(lock) {                                           // also while telling, to keep the states in order
            if (channel !in wanted) return
            if (state == IpCamClient.Status.DIRECT) {
                states.remove(channel)
                direct.add(channel)
                dvr.startChannel(channel)
                if (!dvrStarted) { dvrStarted = true; dvr.start() }
                // Already connected when its cameras come back on screen: replaces what the relay's side just told.
                dvrState?.let { (state, message) -> listener.onState(state, message) }
                return
            }
            if (direct.remove(channel)) dvr.stopChannel(channel)   // the relay is back
            states[channel] = state
            if (direct.isNotEmpty()) return                        // the DVR itself tells its state
            listener.onState(when {
                IpCamClient.Status.CONNECTED in states.values -> DvrClient.State.CONNECTED
                state == IpCamClient.Status.CONNECTING -> DvrClient.State.CONNECTING
                else -> DvrClient.State.DISCONNECTED
            }, message)
        }
    }

    override fun onIpFormat(channel: Int, h265: Boolean, low: Boolean) {}        // always H.264
    override fun onIpFrame(channel: Int, data: ByteArray, keyFrame: Boolean) = listener.onFrame(channel, data, keyFrame)

    // ---- from the DVR itself ----

    override fun onState(state: DvrClient.State, message: String?) {
        synchronized(lock) {
            dvrState = state to message
            if (!relay.used || direct.isNotEmpty()) listener.onState(state, message)
        }
    }
    override fun onStreamInfo(channel: Int, width: Int, height: Int) = listener.onStreamInfo(channel, width, height)
    override fun onFrame(channel: Int, data: ByteArray, keyFrame: Boolean) = listener.onFrame(channel, data, keyFrame)
}
