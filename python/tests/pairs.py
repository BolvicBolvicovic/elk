"""The (link, framing) pairs the tests loop over, named as the config and the old combined names spelled them."""

PAIRS = {
    "tcp": {},
    "udp": {"link": "udp"},
    "rtu-tcp": {"framing": "rtu"},
    "rtu-udp": {"link": "udp", "framing": "rtu"},
    "ascii-tcp": {"framing": "ascii"},
    "ascii-udp": {"link": "udp", "framing": "ascii"},
}


def pair(name):
    """The keyword arguments of endpoint or client options for a pair named like "rtu-tcp"."""
    return dict(PAIRS[name])
