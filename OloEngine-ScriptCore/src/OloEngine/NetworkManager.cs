namespace OloEngine
{
	public static class NetworkManager
	{
		public static bool IsServer => InternalCalls.Network_IsServer();
		public static bool IsClient => InternalCalls.Network_IsClient();
		public static bool IsConnected => InternalCalls.Network_IsConnected();

		public static bool Connect(string address, ushort port)
			=> InternalCalls.Network_Connect(address, port);

		public static void Disconnect()
			=> InternalCalls.Network_Disconnect();

		/// <summary>
		/// Starts a server on <paramref name="port"/>. It listens on 127.0.0.1 only unless
		/// <paramref name="allInterfaces"/> is true: a server other machines must reach
		/// opts in, so local play and tests never trigger the Windows Firewall prompt.
		/// </summary>
		public static bool StartServer(ushort port, bool allInterfaces = false)
			=> InternalCalls.Network_StartServer(port, allInterfaces);

		public static void StopServer()
			=> InternalCalls.Network_StopServer();
	}
}
