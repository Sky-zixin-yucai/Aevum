"""支持 ``python -m libertas.network.http_service``。"""

import sys

from .serve import main

if __name__ == "__main__":
    sys.exit(main())
